/* 对话界面：消息数组、流式渲染、工具调用演示与上下文状态展示 */
(function () {
  'use strict';

  var C = window.ChatContext;
  var M = window.ChatModel;

  var SYSTEM_PROMPT = '你是「对话演示」的中文助手。回答简洁、有条理；需要外部数据时先发起工具调用，拿到 tool 结果后再给出最终答复。';

  var systemMessage = {
    id: C.newId('sys'),
    role: 'system',
    content: SYSTEM_PROMPT,
    createdAt: Date.now()
  };

  var state = {
    messages: [],       // 原始历史，仅 user / assistant / tool
    streaming: false,
    lastContext: null,
    stats: null
  };

  var els = {
    app: document.querySelector('.app'),
    messages: document.getElementById('messages'),
    input: document.getElementById('input'),
    send: document.getElementById('btn-send'),
    clear: document.getElementById('btn-clear'),
    inspect: document.getElementById('btn-inspect'),
    inspectClose: document.getElementById('btn-inspector-close'),
    inspector: document.getElementById('inspector'),
    inspectJson: document.getElementById('inspect-json'),
    inspectMeta: document.getElementById('inspect-meta'),
    statRounds: document.getElementById('stat-rounds'),
    statTokens: document.getElementById('stat-tokens'),
    statCompress: document.getElementById('stat-compress'),
    tokenFill: document.getElementById('token-fill'),
    byteCount: document.getElementById('byte-count'),
    genStatus: document.getElementById('gen-status'),
    modeBadge: document.getElementById('mode-badge'),
    settings: document.getElementById('settings'),
    settingsBtn: document.getElementById('btn-settings'),
    settingsClose: document.getElementById('btn-settings-close'),
    settingsSave: document.getElementById('btn-settings-save'),
    settingsDemo: document.getElementById('btn-settings-demo'),
    settingsNote: document.getElementById('settings-note'),
    cfgMode: document.getElementById('cfg-mode'),
    cfgBase: document.getElementById('cfg-base'),
    cfgKey: document.getElementById('cfg-key'),
    cfgModel: document.getElementById('cfg-model')
  };

  var ROLE_LABEL = {
    system: '系统',
    user: '你',
    assistant: '助手',
    tool: '工具结果'
  };

  /* ============================ 渲染 ============================ */

  function createBubble(message) {
    var wrap = document.createElement('div');
    wrap.className = 'msg msg-' + message.role;
    wrap.dataset.id = message.id;

    var head = document.createElement('div');
    head.className = 'msg-head';

    var role = document.createElement('span');
    role.className = 'role';
    role.textContent = ROLE_LABEL[message.role] || message.role;

    var meta = document.createElement('span');
    meta.className = 'msg-id';
    meta.textContent = '#' + message.id;
    meta.title = message.id;

    head.appendChild(role);
    head.appendChild(meta);

    var body = document.createElement('div');
    body.className = 'msg-body';
    body.textContent = message.content || '';

    wrap.appendChild(head);
    wrap.appendChild(body);
    return { wrap: wrap, body: body };
  }

  function createToolBubble(message) {
    var wrap = document.createElement('div');
    wrap.className = 'msg msg-tool';

    var head = document.createElement('div');
    head.className = 'msg-head';

    var role = document.createElement('span');
    role.className = 'role';
    role.textContent = '工具结果';

    var meta = document.createElement('span');
    meta.className = 'msg-id';
    meta.textContent = 'tool_call_id: ' + message.tool_call_id;
    meta.title = '与 assistant.tool_calls[0].id 对应';

    head.appendChild(role);
    head.appendChild(meta);

    var body = document.createElement('pre');
    body.className = 'msg-body tool-body';
    body.textContent = prettyJson(message.content);

    wrap.appendChild(head);
    wrap.appendChild(body);
    return wrap;
  }

  function prettyJson(raw) {
    try {
      return JSON.stringify(JSON.parse(raw), null, 2);
    } catch (err) {
      return String(raw);
    }
  }

  function appendToolCallLine(node, call) {
    var line = document.createElement('div');
    line.className = 'tool-call-line';
    line.textContent = '→ 发起工具调用 ' + call.name +
      '(' + JSON.stringify(call.arguments) + ') · id ' + call.id;
    node.wrap.appendChild(line);
  }

  function renderEmptyState() {
    var empty = document.createElement('div');
    empty.className = 'empty';
    empty.innerHTML =
      '<div class="empty-icon">✦</div>' +
      '<h2>开始一段对话</h2>' +
      '<p>消息数组带唯一 id，UTF-8 编码后流式返回；上下文保留最近 10 轮，超阈值自动压缩为摘要。</p>' +
      '<div class="chips">' +
      '<button class="chip" type="button" data-suggest="现在几点了？">现在几点了？<em>触发一次工具调用</em></button>' +
      '<button class="chip" type="button" data-suggest="讲讲上下文策略">讲讲上下文策略<em>了解裁剪与压缩</em></button>' +
      '<button class="chip" type="button" data-suggest="你好">你好<em>普通流式回复</em></button>' +
      '</div>';
    els.messages.appendChild(empty);
  }

  function removeEmptyState() {
    var empty = els.messages.querySelector('.empty');
    if (empty) empty.remove();
  }

  function renderStats(stats) {
    var s = stats || {
      keptRounds: 0, maxRounds: C.DEFAULTS.maxRounds, droppedRounds: 0,
      estimatedTokens: 0, tokenThreshold: C.DEFAULTS.tokenThreshold,
      summaryEnabled: false, compressedRounds: 0
    };

    els.statRounds.textContent = s.keptRounds + ' / ' + s.maxRounds +
      (s.droppedRounds ? ' · 丢弃 ' + s.droppedRounds : '');
    els.statTokens.textContent = String(s.estimatedTokens);

    var ratio = s.estimatedTokens / s.tokenThreshold;
    els.tokenFill.style.width = Math.min(100, ratio * 100) + '%';
    els.tokenFill.classList.toggle('warn', ratio >= 0.8 && ratio < 1);
    els.tokenFill.classList.toggle('over', ratio >= 1);

    if (s.summaryEnabled) {
      els.statCompress.hidden = false;
      els.statCompress.textContent = '已压缩 ' + s.compressedRounds + ' 轮为摘要';
    } else {
      els.statCompress.hidden = true;
    }
  }

  function serialize(message) {
    var out = { id: message.id, role: message.role, content: message.content };
    if (message.name) out.name = message.name;
    if (message.tool_calls) out.tool_calls = message.tool_calls;
    if (message.tool_call_id) out.tool_call_id = message.tool_call_id;
    if (message.kind) out.kind = message.kind;
    return out;
  }

  function renderInspector() {
    if (!state.lastContext) {
      els.inspectJson.textContent = '// 还没有发送过消息';
      els.inspectMeta.textContent = '角色：system / user / assistant / tool';
      return;
    }
    els.inspectJson.textContent = JSON.stringify(state.lastContext.map(serialize), null, 2);
    var s = state.stats;
    els.inspectMeta.textContent = state.lastContext.length + ' 条消息 · 估算 ' +
      s.estimatedTokens + ' tokens · 阈值 ' + s.tokenThreshold +
      (s.summaryEnabled ? ' · 已插入摘要' : '');
  }

  /* ============================ 滚动与输入 ============================ */

  function isNearBottom() {
    return els.messages.scrollHeight - els.messages.scrollTop - els.messages.clientHeight < 140;
  }

  function scrollToBottom(force) {
    if (force || isNearBottom()) {
      els.messages.scrollTop = els.messages.scrollHeight;
    }
  }

  function autoResize() {
    els.input.style.height = 'auto';
    els.input.style.height = Math.min(160, els.input.scrollHeight) + 'px';
  }

  function updateByteCount() {
    els.byteCount.textContent = C.utf8Bytes(els.input.value) + ' B';
  }

  function syncSendState() {
    els.send.disabled = state.streaming || els.input.value.trim().length === 0;
    els.clear.disabled = state.streaming;
  }

  function setStreaming(flag) {
    state.streaming = flag;
    els.messages.style.scrollBehavior = flag ? 'auto' : '';
    document.body.classList.toggle('is-streaming', flag);
    els.genStatus.hidden = !flag;
    els.settingsBtn.disabled = flag;
    syncSendState();
  }

  /* ============================ 模型模式与设置 ============================ */

  function renderMode(runtime) {
    els.modeBadge.hidden = false;
    els.modeBadge.dataset.mode = runtime.mode;
    els.modeBadge.textContent = runtime.label;
    els.modeBadge.title = runtime.detail || '';
    var real = runtime.mode === 'proxy' || runtime.mode === 'direct';
    document.body.classList.toggle('is-demo', !real);
  }

  async function applyRuntime() {
    var runtime = await M.refresh();
    renderMode(runtime);
    return runtime;
  }

  function openSettings() {
    els.inspector.hidden = true;
    var cfg = M.getConfig();
    els.cfgMode.value = cfg.mode;
    els.cfgBase.value = cfg.baseUrl;
    els.cfgKey.value = cfg.apiKey;
    els.cfgModel.value = cfg.model;
    els.settingsNote.textContent = '后端代理模式下密钥由 server.js 的环境变量提供，浏览器不接触 Key；直连模式会从浏览器直接请求接口，需要对方允许跨域。';
    els.settings.hidden = false;
  }

  async function saveSettings(forceDemo) {
    var patch = forceDemo ? { mode: 'demo' } : {
      mode: els.cfgMode.value,
      baseUrl: els.cfgBase.value.trim(),
      apiKey: els.cfgKey.value.trim(),
      model: els.cfgModel.value.trim()
    };
    M.saveConfig(patch);
    if (forceDemo) els.settings.hidden = true;
    var runtime = await applyRuntime();
    els.settingsNote.textContent = runtime.label + ' · ' + runtime.detail;
    if (!runtime.mode || runtime.mode === 'demo') {
      els.cfgMode.value = 'demo';
    }
  }

  /* ============================ 发送流程 ============================ */

  function buildAndTrackContext() {
    var built = C.buildContext([systemMessage].concat(state.messages));
    state.lastContext = built.messages;
    state.stats = built.stats;
    renderStats(built.stats);
    renderInspector();
    return built;
  }

  async function sendText(rawText) {
    var text = (rawText || '').trim();
    if (!text || state.streaming) return;

    removeEmptyState();
    var userMessage = {
      id: C.newId('user'),
      role: 'user',
      content: text,
      createdAt: Date.now()
    };
    state.messages.push(userMessage);
    els.messages.appendChild(createBubble(userMessage).wrap);
    scrollToBottom(true);

    els.input.value = '';
    autoResize();
    updateByteCount();
    syncSendState();

    await generateTurn();
  }

  /* 本机高风险操作确认：等待用户点击“允许 / 拒绝” */
  function requestToolConfirm(call, pending) {
    return new Promise(function (resolve) {
      var wrap = document.createElement('div');
      wrap.className = 'msg msg-confirm';

      var head = document.createElement('div');
      head.className = 'msg-head';
      var role = document.createElement('span');
      role.className = 'role';
      role.textContent = '本机操作确认';
      head.appendChild(role);

      var body = document.createElement('div');
      body.className = 'msg-body confirm-body';

      var title = document.createElement('p');
      title.className = 'confirm-title';
      title.textContent = '工具 ' + call.name + ' 需要在本机执行，是否允许？';

      var args = document.createElement('pre');
      args.className = 'confirm-args';
      args.textContent = JSON.stringify(
        (pending && pending.arguments) || call.arguments || {}, null, 2);

      var actions = document.createElement('div');
      actions.className = 'confirm-actions';

      var deny = document.createElement('button');
      deny.type = 'button';
      deny.className = 'ghost-btn';
      deny.textContent = '拒绝';

      var allow = document.createElement('button');
      allow.type = 'button';
      allow.className = 'danger-btn';
      allow.textContent = '允许执行';

      var status = document.createElement('span');
      status.className = 'confirm-status';

      function settle(ok, text) {
        allow.disabled = true;
        deny.disabled = true;
        status.textContent = text;
        resolve(ok);
      }

      allow.addEventListener('click', function () { settle(true, '已允许。'); });
      deny.addEventListener('click', function () { settle(false, '已拒绝。'); });

      actions.appendChild(deny);
      actions.appendChild(allow);
      body.appendChild(title);
      body.appendChild(args);
      body.appendChild(actions);
      body.appendChild(status);
      wrap.appendChild(head);
      wrap.appendChild(body);
      els.messages.appendChild(wrap);
      scrollToBottom(true);
    });
  }

  async function generateTurn() {
    setStreaming(true);
    var active = null; // { message, node, text }：用于请求失败时收尾
    try {
      for (var hop = 0; hop < 4; hop += 1) {
        var built = buildAndTrackContext();

        var assistant = {
          id: C.newId('asst'),
          role: 'assistant',
          content: '',
          createdAt: Date.now()
        };
        state.messages.push(assistant);

        var node = createBubble(assistant);
        node.wrap.classList.add('msg-streaming');
        els.messages.appendChild(node.wrap);
        scrollToBottom(false);

        var text = '';
        var toolCalls = [];
        active = { message: assistant, node: node, text: '' };

        for await (var event of M.stream(built.messages)) {
          if (event.type === 'delta') {
            text += event.text;
            assistant.content = text;
            active.text = text;
            node.body.textContent = text;
            scrollToBottom(false);
          } else if (event.type === 'tool_call') {
            toolCalls.push(event);
          }
        }

        node.wrap.classList.remove('msg-streaming');
        active = null;

        if (!toolCalls.length) break;

        // assistant 发起工具调用：tool_calls[].id 用于关联后续 tool 消息
        assistant.tool_calls = toolCalls.map(function (call) {
          return {
            id: call.id,
            type: 'function',
            function: {
              name: call.name,
              arguments: JSON.stringify(call.arguments)
            }
          };
        });
        toolCalls.forEach(function (call) {
          appendToolCallLine(node, call);
        });
        scrollToBottom(false);

        // 按 native 工具定义的 order 排序后顺序执行（文档 4.3）
        var ordered = toolCalls.slice().sort(function (a, b) {
          return M.orderOf(a.name) - M.orderOf(b.name);
        });

        for (var t = 0; t < ordered.length; t += 1) {
          var call = ordered[t];
          var toolResult = await M.executeTool(call);

          if (toolResult && toolResult.need_confirm) {
            var allowed = await requestToolConfirm(call, toolResult);
            if (allowed) {
              toolResult = await M.executeTool(call, { confirm: true });
            } else {
              toolResult = {
                ok: false,
                denied: true,
                tool: call.name,
                tool_call_id: call.id,
                result: '用户拒绝了该高风险操作。'
              };
            }
          }

          var toolMessage = {
            id: C.newId('tool'),
            role: 'tool',
            name: call.name,
            tool_call_id: call.id,
            content: JSON.stringify(toolResult),
            createdAt: Date.now()
          };
          state.messages.push(toolMessage);
          els.messages.appendChild(createToolBubble(toolMessage));
        }
        scrollToBottom(false);
      }
    } catch (err) {
      if (active) {
        active.node.wrap.classList.remove('msg-streaming');
        active.message.content = active.text || '（生成失败）';
        active.node.body.textContent = active.message.content;
      }
      appendError(err && err.message ? err.message : String(err));
    } finally {
      setStreaming(false);
      buildAndTrackContext(); // 用最终消息数组刷新统计与 JSON 面板
      scrollToBottom(false);
    }
  }

  function appendError(message) {
    var wrap = document.createElement('div');
    wrap.className = 'msg msg-error';

    var head = document.createElement('div');
    head.className = 'msg-head';
    var role = document.createElement('span');
    role.className = 'role';
    role.textContent = '错误';
    head.appendChild(role);

    var body = document.createElement('div');
    body.className = 'msg-body';
    body.textContent = message + '\n可在「模型设置」中检查接口配置，或切回本地演示。';

    wrap.appendChild(head);
    wrap.appendChild(body);
    els.messages.appendChild(wrap);
    scrollToBottom(true);
  }

  async function clearContext() {
    if (state.streaming) return;
    state.messages = [];
    state.lastContext = null;
    state.stats = null;
    els.messages.innerHTML = '';
    renderEmptyState();
    renderStats(null);
    renderInspector();
    els.input.focus();
  }

  /* ============================ 事件绑定 ============================ */

  els.send.addEventListener('click', function () { sendText(els.input.value); });

  els.input.addEventListener('input', function () {
    autoResize();
    updateByteCount();
    syncSendState();
  });

  els.input.addEventListener('keydown', function (event) {
    if (event.key === 'Enter' && !event.shiftKey && !event.isComposing) {
      event.preventDefault();
      sendText(els.input.value);
    }
  });

  els.messages.addEventListener('click', function (event) {
    var chip = event.target.closest('.chip');
    if (!chip) return;
    sendText(chip.getAttribute('data-suggest'));
  });

  els.clear.addEventListener('click', clearContext);

  els.inspect.addEventListener('click', function () {
    els.settings.hidden = true;
    els.inspector.hidden = !els.inspector.hidden;
    renderInspector();
  });

  els.inspectClose.addEventListener('click', function () {
    els.inspector.hidden = true;
  });

  els.settingsBtn.addEventListener('click', openSettings);
  els.settingsClose.addEventListener('click', function () {
    els.settings.hidden = true;
  });
  els.settingsSave.addEventListener('click', function () { saveSettings(false); });
  els.settingsDemo.addEventListener('click', function () { saveSettings(true); });

  document.addEventListener('keydown', function (event) {
    if (event.key === 'Escape') {
      els.inspector.hidden = true;
      els.settings.hidden = true;
    }
  });

  /* ============================ 初始化 ============================ */

  renderEmptyState();
  renderStats(null);
  renderInspector();
  updateByteCount();
  syncSendState();
  els.input.focus();
  applyRuntime();
})();