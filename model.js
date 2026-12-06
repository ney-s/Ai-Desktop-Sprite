/* 模型层：自动选择后端代理 / 浏览器直连 / 本地演示，并统一输出流式事件 */
(function (global) {
  'use strict';

  var CONFIG_KEY = 'chat-demo.config.v1';
  var DEFAULTS = { mode: 'auto', baseUrl: '', apiKey: '', model: '' };

  // 无 native 桥接时的本地兜底工具（浏览器直连或纯静态页面）
  var LOCAL_TOOLS = [{
    type: 'function',
    function: {
      name: 'get_current_time',
      description: '获取指定 IANA 时区的当前时间',
      parameters: {
        type: 'object',
        properties: {
          timezone: { type: 'string', description: 'IANA 时区，例如 Asia/Shanghai' }
        },
        required: ['timezone']
      }
    }
  }];

  var nativeTools = null;   // native --list-tools 返回的原始定义
  var nativeDefs = null;    // 转成 OpenAI function 定义
  var bridgeReady = false;  // 是否可调用 /api/tool

  var config = loadConfig();
  var runtime = { mode: 'demo', label: '本地演示', detail: '正在检测运行环境…' };

  /* ---------------------------- 配置 ---------------------------- */

  function loadConfig() {
    var base = {};
    Object.keys(DEFAULTS).forEach(function (key) { base[key] = DEFAULTS[key]; });
    try {
      var raw = global.localStorage.getItem(CONFIG_KEY);
      if (raw) {
        var parsed = JSON.parse(raw);
        Object.keys(DEFAULTS).forEach(function (key) {
          if (typeof parsed[key] === 'string') base[key] = parsed[key];
        });
      }
    } catch (err) {
      /* 隐私模式或禁用存储时忽略 */
    }
    return base;
  }

  function saveConfig(patch) {
    Object.keys(patch || {}).forEach(function (key) {
      if (Object.prototype.hasOwnProperty.call(DEFAULTS, key)) {
        config[key] = String(patch[key] == null ? '' : patch[key]);
      }
    });
    try {
      global.localStorage.setItem(CONFIG_KEY, JSON.stringify(config));
    } catch (err) {
      /* 忽略存储失败 */
    }
    return Object.assign({}, config);
  }

  function getConfig() {
    return Object.assign({}, config);
  }

  function directReady() {
    return Boolean(config.baseUrl && config.apiKey);
  }

  function endpointOf(base) {
    var url = (base || '').replace(/\/+$/, '');
    if (/\/chat\/completions$/.test(url)) return url;
    return url + '/chat/completions';
  }

  function setRuntime(mode, label, detail) {
    runtime.mode = mode;
    runtime.label = label;
    runtime.detail = detail || '';
    return getRuntime();
  }

  function getRuntime() {
    return { mode: runtime.mode, label: runtime.label, detail: runtime.detail };
  }

  /* ---------------------------- 模式检测 ---------------------------- */

  async function fetchHealth() {
    var controller = typeof AbortController !== 'undefined' ? new AbortController() : null;
    var timer = setTimeout(function () {
      if (controller) controller.abort();
    }, 2500);
    try {
      var res = await fetch('/api/health', {
        cache: 'no-store',
        signal: controller ? controller.signal : undefined
      });
      if (!res.ok) return null;
      return await res.json();
    } catch (err) {
      return null;
    } finally {
      clearTimeout(timer);
    }
  }

  async function refresh() {
    if (config.mode === 'direct') {
      clearBridge();
      if (directReady()) {
        return setRuntime('direct', '浏览器直连', '模型：' + (config.model || '默认模型'));
      }
      return setRuntime('demo', '本地演示', '直连配置不完整：需要 Base URL 与 API Key');
    }

    var health = await fetchHealth();

    if (health && health.ok) {
      if (health.native) {
        await loadNativeTools();
      } else {
        clearBridge();
      }

      if (health.configured && config.mode !== 'demo') {
        return setRuntime('proxy', '后端代理', '模型：' + (health.model || '未知') +
          (bridgeReady ? ' · 本机工具' : ''));
      }

      return setRuntime('demo', bridgeReady ? '本地演示 · 本机工具' : '本地演示',
        (bridgeReady ? '本机工具已接入 · ' : '') +
        (health.configured ? '已选择演示回复' : '服务端未配置模型 Key，回复由本地规则生成'));
    }

    clearBridge();
    if (config.mode === 'auto' && directReady()) {
      return setRuntime('direct', '浏览器直连', '模型：' + (config.model || '默认模型'));
    }
    if (config.mode === 'proxy') {
      return setRuntime('demo', '本地演示', '无法连接 /api/health，请确认 server.js 已启动');
    }
    return setRuntime('demo', '本地演示', '未检测到后端服务，可在「模型设置」中直连');
  }

  function clearBridge() {
    nativeTools = null;
    nativeDefs = null;
    bridgeReady = false;
  }

  async function loadNativeTools() {
    try {
      var res = await fetch('/api/tools', { cache: 'no-store' });
      if (!res.ok) throw new Error('tools ' + res.status);
      var data = await res.json();
      if (!data || !Array.isArray(data.tools) || !data.tools.length) {
        throw new Error('工具清单为空');
      }
      nativeTools = data.tools;
      nativeDefs = nativeTools.map(function (tool) {
        return {
          type: 'function',
          function: {
            name: tool.name,
            description: tool.description,
            parameters: tool.parameters || { type: 'object', properties: {} }
          }
        };
      });
      bridgeReady = true;
    } catch (err) {
      clearBridge();
    }
  }

  function currentTools() {
    return bridgeReady && nativeDefs ? nativeDefs : LOCAL_TOOLS;
  }

  function orderOf(name) {
    if (bridgeReady && nativeTools) {
      for (var i = 0; i < nativeTools.length; i += 1) {
        if (nativeTools[i].name === name) return nativeTools[i].order;
      }
    }
    return 999;
  }

  /* ---------------------------- 请求构造 ---------------------------- */

  function toApiMessages(messages) {
    return messages.map(function (message) {
      var out = { role: message.role, content: message.content || '' };
      if (message.name) out.name = message.name;
      if (message.tool_calls) out.tool_calls = message.tool_calls;
      if (message.tool_call_id) out.tool_call_id = message.tool_call_id;
      return out;
    });
  }

  function stream(messages) {
    var payload = toApiMessages(messages);
    if (runtime.mode === 'direct') return streamDirect(payload);
    if (runtime.mode === 'proxy') return streamProxy(payload);
    return LocalModel.stream(messages);
  }

  async function* streamDirect(messages) {
    var controller = new AbortController();
    var timer = setTimeout(function () { controller.abort(); }, 90000);
    try {
      var res = await fetch(endpointOf(config.baseUrl), {
        method: 'POST',
        headers: {
          'Content-Type': 'application/json',
          Authorization: 'Bearer ' + config.apiKey
        },
        body: JSON.stringify({
          model: config.model || 'gpt-4o-mini',
          messages: messages,
          tools: LOCAL_TOOLS,
          stream: true,
          temperature: 0.7
        }),
        signal: controller.signal
      });
      if (!res.ok) throw new Error(await readError(res));
      yield* readSSE(res);
    } finally {
      clearTimeout(timer);
    }
  }

  async function* streamProxy(messages) {
    var controller = new AbortController();
    var timer = setTimeout(function () { controller.abort(); }, 90000);
    try {
      var res = await fetch('/api/chat', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          messages: messages,
          tools: currentTools(),
          model: config.model || undefined
        }),
        signal: controller.signal
      });
      if (!res.ok) throw new Error(await readError(res));
      yield* readSSE(res);
    } finally {
      clearTimeout(timer);
    }
  }

  async function readError(res) {
    var text = '';
    try { text = await res.text(); } catch (err) { text = ''; }
    var detail = text;
    try {
      var data = JSON.parse(text);
      if (data && data.error) detail = data.error.message || data.error;
      else if (data && data.message) detail = data.message;
    } catch (err) {
      /* 非 JSON 错误体，直接使用原文 */
    }
    if (typeof detail !== 'string') detail = JSON.stringify(detail);
    return '接口返回 ' + res.status + (detail ? '：' + detail.slice(0, 240) : '');
  }

  /* ---------------------------- SSE 解析 ---------------------------- */

  function createSSEParser() {
    var buffer = '';
    var calls = [];
    var finished = false;

    function merge(deltas) {
      deltas.forEach(function (item) {
        var index = typeof item.index === 'number' ? item.index : calls.length;
        var slot = calls[index] || (calls[index] = { id: '', name: '', args: '' });
        if (item.id) slot.id = item.id;
        if (item.function) {
          if (item.function.name) slot.name += item.function.name;
          if (item.function.arguments) slot.args += item.function.arguments;
        }
      });
    }

    function handleLine(rawLine) {
      var line = rawLine.trim();
      if (!line || line.charAt(0) === ':') return [];
      if (line.indexOf('data:') !== 0) return [];

      var payload = line.slice(5).trim();
      if (payload === '[DONE]') {
        finished = true;
        return [];
      }

      var data;
      try {
        data = JSON.parse(payload);
      } catch (err) {
        return [];
      }

      if (data && data.error) {
        throw new Error(data.error.message || '接口返回错误');
      }

      var choice = data && data.choices && data.choices[0];
      if (!choice) return [];

      var events = [];
      var delta = choice.delta || {};
      if (typeof delta.content === 'string' && delta.content) {
        events.push({ type: 'delta', text: delta.content });
      }
      if (delta.tool_calls) merge(delta.tool_calls);
      if (choice.finish_reason === 'tool_calls') finished = true;
      return events;
    }

    return {
      push: function (text) {
        buffer += text;
        var events = [];
        var index;
        while ((index = buffer.indexOf('\n')) >= 0) {
          var line = buffer.slice(0, index);
          buffer = buffer.slice(index + 1);
          var parsed = handleLine(line);
          if (parsed.length) events = events.concat(parsed);
        }
        return events;
      },
      flush: function () {
        var events = [];
        if (buffer.trim()) {
          events = handleLine(buffer);
          buffer = '';
        }
        return events;
      },
      done: function () {
        return finished;
      },
      toolCalls: function () {
        var result = [];
        calls.forEach(function (call, index) {
          if (!call || !call.name) return;
          var args = {};
          try {
            args = call.args ? JSON.parse(call.args) : {};
          } catch (err) {
            args = {};
          }
          result.push({
            type: 'tool_call',
            id: call.id || ('call_' + index),
            name: call.name,
            arguments: args
          });
        });
        return result;
      }
    };
  }

  async function* readSSE(res) {
    if (!res.body || typeof res.body.getReader !== 'function') {
      var text = await res.text();
      throw new Error(text.slice(0, 240) || '接口未返回流式响应');
    }

    var reader = res.body.getReader();
    var decoder = new TextDecoder('utf-8');
    var parser = createSSEParser();

    while (true) {
      var step = await reader.read();
      if (step.done) break;
      var events = parser.push(decoder.decode(step.value, { stream: true }));
      for (var i = 0; i < events.length; i += 1) yield events[i];
      if (parser.done()) break;
    }

    var tail = parser.push(decoder.decode());
    for (var j = 0; j < tail.length; j += 1) yield tail[j];

    var flushed = parser.flush();
    for (var k = 0; k < flushed.length; k += 1) yield flushed[k];

    if (parser.done()) {
      try { reader.cancel(); } catch (err) { /* 已结束 */ }
    }

    var calls = parser.toolCalls();
    for (var c = 0; c < calls.length; c += 1) yield calls[c];
  }

  /* ---------------------------- 工具执行 ---------------------------- */

  async function executeTool(call, options) {
    var opts = options || {};

    if (bridgeReady) {
      try {
        var res = await fetch('/api/tool', {
          method: 'POST',
          headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({
            name: call.name,
            arguments: call.arguments || {},
            confirm: opts.confirm === true
          })
        });
        var data = null;
        try { data = await res.json(); } catch (err) { data = null; }

        if (!res.ok) {
          return {
            ok: false,
            tool: call.name,
            tool_call_id: call.id,
            result: (data && (data.error || data.result)) || ('native 接口 ' + res.status)
          };
        }
        if (!data || typeof data !== 'object') {
          return { ok: false, tool: call.name, tool_call_id: call.id, result: 'native 返回为空' };
        }
        if (!data.tool) data.tool = call.name;
        if (!data.tool_call_id) data.tool_call_id = call.id;
        return data;
      } catch (err) {
        return {
          ok: false,
          tool: call.name,
          tool_call_id: call.id,
          result: '调用 native 失败：' + (err && err.message ? err.message : String(err))
        };
      }
    }

    if (call.name === 'get_current_time') {
      return {
        ok: true,
        tool: call.name,
        tool_call_id: call.id,
        result: formatNow(call.arguments && call.arguments.timezone)
      };
    }
    return {
      ok: false,
      tool: call.name,
      tool_call_id: call.id,
      result: '当前模式没有本机工具桥接，无法执行 ' + call.name
    };
  }

  function formatNow(timezone) {
    try {
      return new Date().toLocaleString('zh-CN', {
        timeZone: timezone || 'Asia/Shanghai',
        hour12: false,
        dateStyle: 'medium',
        timeStyle: 'medium'
      });
    } catch (err) {
      return new Date().toISOString();
    }
  }

  /* ---------------------------- 本地演示模型 ---------------------------- */

  var LocalModel = (function () {
    var encoder = new TextEncoder();
    var decoder = new TextDecoder('utf-8');

    function sleep(ms) {
      return new Promise(function (resolve) { setTimeout(resolve, ms); });
    }

    function pick(list) {
      return list[Math.floor(Math.random() * list.length)];
    }

    function short(text, max) {
      var flat = (text || '').replace(/\s+/g, ' ').trim();
      return flat.length > max ? flat.slice(0, max) + '…' : flat;
    }

    /** 按 UTF-8 字节切片，再用 TextDecoder 的 stream 模式解码 */
    function* utf8Chunks(text) {
      var bytes = encoder.encode(text);
      var offset = 0;
      while (offset < bytes.length) {
        var size = 1 + Math.floor(Math.random() * 4);
        var slice = bytes.subarray(offset, offset + size);
        offset += size;
        var piece = decoder.decode(slice, { stream: true });
        if (piece) yield { type: 'delta', text: piece };
      }
      var tail = decoder.decode();
      if (tail) yield { type: 'delta', text: tail };
    }

    function needsTool(content) {
      return /(现在|当前)?\s*(几点|时间)|what\s*time/i.test(content || '');
    }

    function matchApp(content) {
      var matched = /打开\s*(记事本|计算器|画图|资源管理器)/.exec(content || '');
      return matched ? matched[1] : null;
    }

    function compose(messages, last, lastUser) {
      if (last && last.role === 'tool') {
        var data = {};
        try { data = JSON.parse(last.content); } catch (err) { data = {}; }
        return '工具 ' + (last.name || 'tool') + ' 返回：' + (data.result || last.content) + '。\n\n' +
          pick([
            '这个结果来自本地工具，不是模型的记忆。',
            '工具结果已经作为 role=tool 的消息写回上下文。',
            '接下来你可以继续追问，工具调用 id 会一直保留在消息数组里。'
          ]) +
          '\n（tool_call_id = ' + last.tool_call_id + '）';
      }

      var q = (lastUser && lastUser.content || '').trim();
      var round = messages.filter(function (m) { return m.role === 'user'; }).length;
      var earlier = messages
        .filter(function (m) { return m.role === 'user'; })
        .slice(-3, -1)
        .map(function (m) { return short(m.content, 18); });

      if (/^(你好|hi|hello|嗨)/i.test(q)) {
        return pick([
          '你好，很高兴见到你。\n\n试试输入「现在几点了」，我会先调用工具，再根据结果回答。',
          '你好！我是本地演示模式下的助手。\n\n输入「现在几点了」可以观察一次完整的工具调用链路。',
          '嗨，我在。\n\n这个页面会把每条消息的 id 和工具调用 id 都展示出来，方便对照。'
        ]);
      }

      if (/上下文|压缩|摘要|token|轮次/i.test(q)) {
        return [
          '当前上下文策略：',
          '',
          '1. 保留最近 10 轮对话，超出后每次丢弃最早的两条；',
          '2. 发送前估算 token，超过 ' + global.ChatContext.DEFAULTS.tokenThreshold + ' 时把更早的轮次压缩成一条 system 摘要；',
          '3. 每条消息都有唯一 id，工具结果通过 tool_call_id 与 assistant.tool_calls 对应。',
          '',
          '右上角「上下文 JSON」展示的就是真正发送给模型的数组。'
        ].join('\n');
      }

      var opener = pick([
        '收到第 ' + round + ' 轮输入：「' + short(q, 60) + '」',
        '第 ' + round + ' 轮，我记下了：「' + short(q, 60) + '」',
        '这是第 ' + round + ' 轮对话，你提到：「' + short(q, 60) + '」'
      ]);
      var bridge = earlier.length
        ? '我还记得你之前问过：' + earlier.join('；') + '。'
        : '这是本次会话的第一个话题。';
      var closing = pick([
        '当前处于本地演示模式，回复由规则动态生成；在「模型设置」里配置接口后会切换为真实模型。',
        '这段文字同样按 UTF-8 字节切片流式输出，和真实接口的渲染路径一致。',
        '你可以继续追问，或点「上下文 JSON」核对实际发送的消息。'
      ]);

      return [opener, '', bridge, '', closing].join('\n');
    }

    async function* stream(messages) {
      var last = messages[messages.length - 1];
      var lastUser = null;
      for (var i = messages.length - 1; i >= 0; i -= 1) {
        if (messages[i].role === 'user') { lastUser = messages[i]; break; }
      }

      await sleep(240 + Math.random() * 260);

      if (last && last.role === 'user' && lastUser && needsTool(lastUser.content)) {
        await sleep(180);
        yield {
          type: 'tool_call',
          id: 'call_' + Math.random().toString(36).slice(2, 10),
          name: 'get_current_time',
          arguments: { timezone: 'Asia/Shanghai' }
        };
        return;
      }

      if (bridgeReady && last && last.role === 'user' && lastUser) {
        var app = matchApp(lastUser.content);
        if (app) {
          await sleep(180);
          yield {
            type: 'tool_call',
            id: 'call_' + Math.random().toString(36).slice(2, 10),
            name: 'open_app',
            arguments: { app: app }
          };
          return;
        }
      }

      var reply = compose(messages, last, lastUser);
      for (var chunk of utf8Chunks(reply)) {
        yield chunk;
        await sleep(6 + Math.random() * 8);
      }
    }

    return { stream: stream };
  })();

  global.ChatModel = {
    TOOLS: LOCAL_TOOLS,
    refresh: refresh,
    getRuntime: getRuntime,
    getConfig: getConfig,
    saveConfig: saveConfig,
    stream: stream,
    executeTool: executeTool,
    orderOf: orderOf,
    isBridgeReady: function () { return bridgeReady; }
  };
})(typeof window !== 'undefined' ? window : globalThis);