/* ContextManager：消息唯一 id、轮次裁剪、token 估算与摘要压缩。 */
(function (global) {
  'use strict';

  var DEFAULTS = {
    maxRounds: 10,          // 保留最近 10 轮
    dropCount: 2,           // 超出后丢弃最早的两条
    tokenThreshold: 1800,   // token 估算阈值
    keepRecentRounds: 3,    // 压缩时保留原文的最近轮次
    messageOverhead: 4      // 每条消息的固定开销
  };

  var seq = 0;

  function newId(prefix) {
    seq += 1;
    var rand = Math.random().toString(36).slice(2, 8);
    var stamp = Date.now().toString(36);
    return (prefix || 'msg') + '_' + stamp + seq.toString(36) + rand;
  }

  /** UTF-8 编码后的字节长度 */
  function utf8Bytes(text) {
    return new TextEncoder().encode(text || '').length;
  }

  /** 粗略 token 估算：CJK 字符约 1 token/字，其余约 4 字符/token */
  function estimateTokens(text) {
    if (!text) return 0;
    var cjk = 0;
    var other = 0;
    for (var i = 0; i < text.length; i += 1) {
      var code = text.codePointAt(i);
      if (
        (code >= 0x4e00 && code <= 0x9fff) ||
        (code >= 0x3040 && code <= 0x30ff) ||
        (code >= 0x3000 && code <= 0x303f) ||
        (code >= 0xff00 && code <= 0xffef)
      ) {
        cjk += 1;
      } else {
        other += 1;
      }
    }
    return Math.ceil(cjk + other / 4);
  }

  function countTokens(messages) {
    return messages.reduce(function (sum, message) {
      var payload = (message.content || '') +
        (message.tool_calls ? JSON.stringify(message.tool_calls) : '');
      return sum + estimateTokens(payload) + DEFAULTS.messageOverhead;
    }, 0);
  }

  /** 以 user 消息作为一轮的起点，system 摘要等归入 preamble */
  function splitRounds(messages) {
    var preamble = [];
    var rounds = [];
    var current = null;
    messages.forEach(function (message) {
      if (message.role === 'user') {
        current = [message];
        rounds.push(current);
      } else if (current) {
        current.push(message);
      } else {
        preamble.push(message);
      }
    });
    return { preamble: preamble, rounds: rounds };
  }

  function cut(text, max) {
    var flat = (text || '').replace(/\s+/g, ' ').trim();
    return flat.length > max ? flat.slice(0, max) + '…' : flat;
  }

  /** 把更早的轮次压成一条 system 摘要 */
  function buildSummaryMessage(rounds) {
    var lines = [];
    rounds.forEach(function (round, index) {
      var user = round.filter(function (m) { return m.role === 'user'; })[0];
      var answers = round.filter(function (m) {
        return m.role === 'assistant' && (m.content || '').trim();
      });
      var tools = round.filter(function (m) { return m.role === 'tool'; });

      if (user) lines.push('- 用户第 ' + (index + 1) + ' 问：' + cut(user.content, 50));
      if (tools.length) {
        lines.push('  · 调用工具：' + tools.map(function (t) { return t.name || 'tool'; }).join('、'));
      }
      if (answers.length) {
        lines.push('  · 助手回答要点：' + cut(answers[answers.length - 1].content, 60));
      }
    });

    return {
      id: newId('sum'),
      role: 'system',
      kind: 'summary',
      content: '以下是对更早对话的摘要（原文已压缩以节省上下文）：\n' + lines.join('\n'),
      createdAt: Date.now(),
      meta: { compressedRounds: rounds.length }
    };
  }

  function flatten(preamble, rounds) {
    var result = preamble.slice();
    rounds.forEach(function (round) {
      result = result.concat(round);
    });
    return result;
  }

  /**
   * 生成实际发送给模型的消息数组：
   * 1) 保留最近 maxRounds 轮，超出后丢弃最早的 dropCount 条；
   * 2) token 超过阈值时，把较早的轮次压缩成一条摘要。
   */
  function buildContext(messages, options) {
    var opts = {};
    Object.keys(DEFAULTS).forEach(function (key) { opts[key] = DEFAULTS[key]; });
    Object.keys(options || {}).forEach(function (key) { opts[key] = options[key]; });

    var parts = splitRounds(messages);
    var allRounds = parts.rounds;
    var rounds = allRounds.slice();
    var droppedRounds = 0;

    if (rounds.length > opts.maxRounds) {
      var before = rounds.length;
      while (rounds.length > opts.maxRounds) {
        rounds.splice(0, Math.min(opts.dropCount, rounds.length - opts.maxRounds));
      }
      droppedRounds = before - rounds.length;
    }

    var summary = null;
    var compressedRounds = 0;
    var used = flatten(parts.preamble, rounds);

    if (countTokens(used) > opts.tokenThreshold && rounds.length > opts.keepRecentRounds) {
      var splitAt = rounds.length - opts.keepRecentRounds;
      summary = buildSummaryMessage(rounds.slice(0, splitAt));
      compressedRounds = splitAt;
      used = parts.preamble.concat([summary], flatten([], rounds.slice(splitAt)));
    }

    return {
      messages: used,
      stats: {
        totalRounds: allRounds.length,
        keptRounds: rounds.length,
        droppedRounds: droppedRounds,
        compressedRounds: compressedRounds,
        summaryEnabled: summary !== null,
        estimatedTokens: countTokens(used),
        rawTokens: countTokens(flatten(parts.preamble, allRounds)),
        tokenThreshold: opts.tokenThreshold,
        maxRounds: opts.maxRounds
      }
    };
  }

  global.ChatContext = {
    DEFAULTS: DEFAULTS,
    newId: newId,
    utf8Bytes: utf8Bytes,
    estimateTokens: estimateTokens,
    countTokens: countTokens,
    splitRounds: splitRounds,
    buildSummaryMessage: buildSummaryMessage,
    buildContext: buildContext
  };
})(typeof window !== 'undefined' ? window : globalThis);