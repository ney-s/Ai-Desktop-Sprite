#!/usr/bin/env node
'use strict';

/**
 * 零依赖本地服务：
 *   node server.js
 *   GET  /            静态页面
 *   GET  /api/health  运行状态
 *   POST /api/chat    转发到 OpenAI 兼容接口，并以 SSE 流式返回
 *
 * 可用环境变量：
 *   PORT             端口，默认 3000
 *   OPENAI_BASE_URL  例如 https://api.openai.com/v1
 *   OPENAI_API_KEY   服务端密钥（浏览器不接触）
 *   OPENAI_MODEL     默认模型名
 *   SYSTEM_PROMPT    可选的附加系统提示词
 */

const http = require('http');
const https = require('https');
const fs = require('fs');
const path = require('path');
const { spawn } = require('child_process');

const PORT = Number(process.env.PORT) || 3000;
const HOST = process.env.HOST || '127.0.0.1';
const BASE_URL = (process.env.OPENAI_BASE_URL || 'https://api.openai.com/v1').replace(/\/+$/, '');
const API_KEY = process.env.OPENAI_API_KEY || '';
const MODEL = process.env.OPENAI_MODEL || 'gpt-4o-mini';
const SYSTEM_PROMPT = process.env.SYSTEM_PROMPT || '';
const ROOT = __dirname;
const NATIVE_BIN = process.env.NATIVE_BIN || path.join(ROOT, 'native', 'spirit_day12.exe');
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
  sendJson(res, 200, {
    ok: true,
    configured: Boolean(API_KEY),
    model: MODEL,
    baseUrl: BASE_URL,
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

async function chat(req, res) {
  let payload;
  try {
    payload = JSON.parse((await readBody(req)) || '{}');
  } catch (err) {
    sendJson(res, 400, { error: '请求体不是合法 JSON' });
    return;
  }

  if (!API_KEY) {
    sendJson(res, 503, { error: '服务端未配置 OPENAI_API_KEY' });
    return;
  }
  if (!Array.isArray(payload.messages) || payload.messages.length === 0) {
    sendJson(res, 400, { error: 'messages 不能为空' });
    return;
  }

  const messages = payload.messages.slice();
  if (SYSTEM_PROMPT && !messages.some((m) => m.role === 'system')) {
    messages.unshift({ role: 'system', content: SYSTEM_PROMPT });
  }

  const hasTools = Array.isArray(payload.tools) && payload.tools.length > 0;
  const upstreamBody = JSON.stringify({
    model: payload.model || MODEL,
    messages,
    tools: hasTools ? payload.tools : undefined,
    tool_choice: hasTools ? 'auto' : undefined,
    temperature: typeof payload.temperature === 'number' ? payload.temperature : 0.7,
    stream: true
  });

  const target = new URL(BASE_URL + '/chat/completions');
  const transport = target.protocol === 'http:' ? http : https;

  const upstream = transport.request({
    protocol: target.protocol,
    hostname: target.hostname,
    port: target.port || undefined,
    path: target.pathname + target.search,
    method: 'POST',
    headers: {
      'Content-Type': 'application/json',
      Accept: 'text/event-stream',
      Authorization: 'Bearer ' + API_KEY,
      'Content-Length': Buffer.byteLength(upstreamBody)
    }
  }, (upRes) => {
    res.writeHead(upRes.statusCode || 502, {
      'Content-Type': upRes.headers['content-type'] || 'text/event-stream; charset=utf-8',
      'Cache-Control': 'no-store',
      Connection: 'keep-alive',
      'X-Accel-Buffering': 'no'
    });
    upRes.pipe(res);
    upRes.on('error', () => res.end());
  });

  upstream.on('error', (err) => {
    if (!res.headersSent) sendJson(res, 502, { error: '上游请求失败：' + err.message });
    else res.end();
  });

  res.on('close', () => {
    if (!res.writableEnded) upstream.destroy();
  });

  upstream.end(upstreamBody);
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
  if (API_KEY) {
    console.log('模型: ' + MODEL + ' · 上游: ' + BASE_URL);
  } else {
    console.log('未设置 OPENAI_API_KEY，页面会回退到本地演示模式。');
    console.log('示例：OPENAI_API_KEY=sk-xxx OPENAI_BASE_URL=https://api.deepseek.com/v1 OPENAI_MODEL=deepseek-chat node server.js');
  }
});