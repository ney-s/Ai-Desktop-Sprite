#!/usr/bin/env node
'use strict';

/**
 * 零依赖本地服务：
 *   node server.js
 *   GET  /            静态页面
 *   GET  /api/health  运行状态
 *   POST /api/chat    通过 C 模块请求 DeepSeek，并转发 SSE 回复
 *
 * 可用环境变量：
 *   PORT             端口，默认 3000
 *   DEEPSEEK_API_KEY  C 模块读取的 DeepSeek 密钥
 *   SYSTEM_PROMPT    可选的附加系统提示词
 */

const http = require('http');
const fs = require('fs');
const path = require('path');
const { spawn } = require('child_process');

const PORT = Number(process.env.PORT) || 3000;
const HOST = process.env.HOST || '127.0.0.1';
const MODEL = 'deepseek-flash';
const SYSTEM_PROMPT = process.env.SYSTEM_PROMPT || '';
const ROOT = __dirname;
const NATIVE_BIN = process.env.NATIVE_BIN || path.join(ROOT, 'native', 'spirit_day12.exe');
const AI_BIN = path.join(ROOT, 'app', 'ai', 'deepseek_web.exe');
const MAX_BODY = 2 * 1024 * 1024;

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.ico': 'image/x-icon'
};

function sendJson(res, status, data) {
  const body = JSON.stringify(data);
  res.writeHead(status, {
    'Content-Type': 'application/json; charset=utf-8',
    'Cache-Control': 'no-store'
  });
  res.end(body);
}

function serveStatic(req, res, pathname) {
  let relative = pathname;
  try {
    relative = decodeURIComponent(pathname);
  } catch (err) {
    sendJson(res, 400, { error: '非法路径' });
    return;
  }
  if (relative === '/') relative = '/index.html';

  const filePath = path.resolve(ROOT, '.' + relative);
  if (filePath !== ROOT && !filePath.startsWith(ROOT + path.sep)) {
    sendJson(res, 403, { error: '禁止访问' });
    return;
  }

  fs.readFile(filePath, (err, buffer) => {
    if (err) {
      sendJson(res, 404, { error: '文件不存在' });
      return;
    }
    res.writeHead(200, {
      'Content-Type': MIME[path.extname(filePath).toLowerCase()] || 'application/octet-stream',
      'Cache-Control': 'no-store'
    });
    res.end(buffer);
  });
}

function readBody(req) {
  return new Promise((resolve, reject) => {
    let size = 0;
    const chunks = [];
    req.on('data', (chunk) => {
      size += chunk.length;
      if (size > MAX_BODY) {
        reject(new Error('请求体过大'));
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => resolve(Buffer.concat(chunks).toString('utf8')));
    req.on('error', reject);
  });
}

function health(res) {
  const chatBuilt = fs.existsSync(AI_BIN);
  const hasKey = Boolean(process.env.DEEPSEEK_API_KEY);
  sendJson(res, 200, {
    ok: true,
    configured: chatBuilt && hasKey,
    model: MODEL,
    baseUrl: 'https://api.deepseek.com',
    chatIssue: !chatBuilt ? 'DeepSeek C 模块未编译，请运行 app/ai/build_web.bat。'
      : !hasKey ? '服务端未设置 DEEPSEEK_API_KEY。' : '',
    native: fs.existsSync(NATIVE_BIN)
  });
}

/* ---------------------------- native 桥接 ---------------------------- */

function parseNativeOutput(text) {
  const lines = String(text || '').trim().split(/\r?\n/).filter(Boolean);
  for (let i = lines.length - 1; i >= 0; i -= 1) {
    const line = lines[i].trim();
    if (line.startsWith('{') || line.startsWith('[')) {
      try {
        return JSON.parse(line);
      } catch (err) {
        /* 继续尝试上一行 */
      }
    }
  }
  throw new Error('native 输出不是 JSON：' + String(text || '').slice(0, 200));
}

function runNative(args, timeoutMs) {
  return new Promise((resolve, reject) => {
    if (!fs.existsSync(NATIVE_BIN)) {
      reject(new Error('native 程序不存在：' + NATIVE_BIN));
      return;
    }

    const child = spawn(NATIVE_BIN, args, { windowsHide: true });
    let stdout = '';
    let stderr = '';
    let settled = false;
    const timer = setTimeout(() => {
      if (settled) return;
      settled = true;
      child.kill();
      reject(new Error('native 工具执行超时'));
    }, timeoutMs || 90000);

    child.stdout.setEncoding('utf8');
    child.stderr.setEncoding('utf8');
    child.stdout.on('data', (chunk) => { stdout += chunk; });
    child.stderr.on('data', (chunk) => { stderr += chunk; });
    child.on('error', (err) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      reject(err);
    });
    child.on('close', (code) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      try {
        resolve(parseNativeOutput(stdout));
      } catch (err) {
        reject(new Error('native 执行失败（code ' + code + '）' +
          (stderr ? '：' + stderr.trim().slice(0, 200) : '')));
      }
    });
  });
}

async function listTools(res) {
  try {
    const tools = await runNative(['--list-tools'], 15000);
    sendJson(res, 200, { ok: true, tools });
  } catch (err) {
    sendJson(res, 502, { error: err.message });
  }
}

async function tool(req, res) {
  let payload;
  try {
    payload = JSON.parse((await readBody(req)) || '{}');
  } catch (err) {
    sendJson(res, 400, { error: '请求体不是合法 JSON' });
    return;
  }

  if (typeof payload.name !== 'string' || !payload.name) {
    sendJson(res, 400, { error: 'name 不能为空' });
    return;
  }

  const args = payload.arguments && typeof payload.arguments === 'object'
    ? payload.arguments
    : {};
  const argv = ['--call', payload.name, JSON.stringify(args)];
  if (payload.confirm === true) {
    argv.push('--yes');
  }

  try {
    const result = await runNative(argv, 90000);
    sendJson(res, 200, result);
  } catch (err) {
    sendJson(res, 502, { error: err.message });
  }
}

function streamDeepSeek(res, body) {
  const child = spawn(AI_BIN, [], { windowsHide: true });
  let prefix = Buffer.alloc(0);
  let stderr = '';

  function fail(status, message) {
    if (res.destroyed || res.writableEnded) return;
    if (res.headersSent) res.destroy();
    else sendJson(res, status, { error: message });
  }

  const timer = setTimeout(() => {
    child.kill();
    fail(504, 'DeepSeek C 模块请求超时。');
  }, 90000);
  res.once('close', () => {
    clearTimeout(timer);
    if (child.exitCode === null && child.signalCode === null) child.kill();
  });
  child.once('error', () => {
    clearTimeout(timer);
    fail(502, '无法启动 DeepSeek C 模块，请重新编译。');
  });
  child.stderr.setEncoding('utf8');
  child.stderr.on('data', (chunk) => {
    if (stderr.length < 512) stderr += chunk.slice(0, 512 - stderr.length);
  });
  child.stdin.on('error', () => {
    // An early exit closes stdin. The close event reports the child diagnostic.
  });
  child.stdout.once('error', () => fail(502, '无法读取 DeepSeek C 模块的回复。'));
  child.once('close', (code) => {
    clearTimeout(timer);
    if (res.destroyed || res.writableEnded) return;
    if (code !== 0 || !res.headersSent) {
      fail(502, stderr.trim() || 'DeepSeek C 模块未返回完整响应。');
      return;
    }
    res.end();
  });

  function readStatus(chunk) {
    prefix = Buffer.concat([prefix, chunk]);
    const newline = prefix.indexOf(10);
    if (newline < 0 && prefix.length <= 3) return;
    child.stdout.removeListener('data', readStatus);

    const statusText = newline === 3 ? prefix.toString('ascii', 0, 3) : '';
    const status = /^[0-9]{3}$/.test(statusText) ? Number(statusText) : 0;
    if (status !== 200) {
      if (status >= 400 && status <= 599) {
        fail(status, 'DeepSeek 请求失败，请检查密钥、账户额度或稍后重试。');
      } else {
        fail(502, 'DeepSeek C 模块返回了异常状态。');
      }
      return;
    }

    res.writeHead(200, {
      'Content-Type': 'text/event-stream; charset=utf-8',
      'Cache-Control': 'no-store',
      'X-Accel-Buffering': 'no'
    });
    const remaining = prefix.subarray(newline + 1);
    if (remaining.length) res.write(remaining);
    prefix = null;
    child.stdout.pipe(res, { end: false });
  }
  child.stdout.on('data', readStatus);
  child.stdin.end(body, 'utf8');
}

async function chat(req, res) {
  let payload;
  try {
    payload = JSON.parse((await readBody(req)) || '{}');
  } catch (err) {
    sendJson(res, 400, { error: '请求体不是合法 JSON' });
    return;
  }

  if (!process.env.DEEPSEEK_API_KEY) {
    sendJson(res, 503, { error: '服务端未配置 DEEPSEEK_API_KEY' });
    return;
  }
  if (!fs.existsSync(AI_BIN)) {
    sendJson(res, 503, { error: '请先运行 app/ai/build_web.bat 编译 DeepSeek C 模块' });
    return;
  }
  if (!payload || !Array.isArray(payload.messages) || payload.messages.length === 0 ||
      !payload.messages.every((message) => message && typeof message.role === 'string')) {
    sendJson(res, 400, { error: 'messages 不能为空' });
    return;
  }

  const messages = payload.messages.slice();
  if (SYSTEM_PROMPT && !messages.some((m) => m.role === 'system')) {
    messages.unshift({ role: 'system', content: SYSTEM_PROMPT });
  }

  const hasTools = Array.isArray(payload.tools) && payload.tools.length > 0;
  const upstreamBody = JSON.stringify({
    model: MODEL,
    messages,
    tools: hasTools ? payload.tools : undefined,
    tool_choice: hasTools ? 'auto' : undefined,
    thinking: { type: 'disabled' },
    stream: true
  });
  if (!res.destroyed) streamDeepSeek(res, upstreamBody);
}

const server = http.createServer((req, res) => {
  const pathname = new URL(req.url, 'http://localhost').pathname;

  if (pathname === '/api/health') {
    health(res);
    return;
  }

  if (pathname === '/api/tools') {
    listTools(res);
    return;
  }

  if (pathname === '/api/tool') {
    if (req.method !== 'POST') {
      sendJson(res, 405, { error: '仅支持 POST' });
      return;
    }
    tool(req, res).catch((err) => {
      if (!res.headersSent) sendJson(res, 500, { error: err.message });
      else res.end();
    });
    return;
  }

  if (pathname === '/api/chat') {
    if (req.method !== 'POST') {
      sendJson(res, 405, { error: '仅支持 POST' });
      return;
    }
    chat(req, res).catch((err) => {
      if (!res.headersSent) sendJson(res, 500, { error: err.message });
      else res.end();
    });
    return;
  }

  serveStatic(req, res, pathname);
});

server.listen(PORT, HOST, () => {
  console.log('对话演示已启动: http://' + HOST + ':' + PORT);
  console.log('native 桥接: ' + NATIVE_BIN + (fs.existsSync(NATIVE_BIN) ? '（可用）' : '（未找到）'));
  console.log('DeepSeek C 模块: ' + MODEL + (fs.existsSync(AI_BIN) ? '（已编译）' : '（请先运行 app/ai/build_web.bat）'));
  if (!process.env.DEEPSEEK_API_KEY) console.log('未设置 DEEPSEEK_API_KEY，后端模式不可用。');
});
