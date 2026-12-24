"use strict";
const $ = selector => document.querySelector(selector);
const nav = [...document.querySelectorAll("nav a")];
const dialog = $("dialog");
const initial = location.hash.slice(1);
if (/^[\w-]{43}$/.test(initial)) {
    sessionStorage.setItem("qlume-token", initial);
    history.replaceState(null, "", "/");
}
let state, busy = false;
const names = {intent: "意图模型", direct: "直接朗读", embedding: "向量模型", main: "主模型", vision: "视觉模型", fast: "轻量模型", asr: "语音识别",
    image: "图片生成", tts: "语音合成", local: "本地处理", digest: "群聊总结",
    manage_reminder: "定时提醒",
    "fast->main": "轻量回退", "vision->main": "视觉回退"};
const statuses = {ignored: "未接话", ok: "已送达", send_error: "发送异常", model_error: "模型异常", media_error: "媒体异常",
    silent: "静默", failed: "失败", cancelled: "已取消", pending: "待发送",
    sending: "发送中", sent: "已发送", uncertain: "待确认"};
const controls = [
    ["intent", "意图识别", "启用需先配置意图模型，暂停后仅文字回答，不调用工具"],
    ["tools", "Agent 工具", "暂停全部工具，包括联网搜索与群聊总结"],
    ["guest_tools", "访客工具", "仅限制普通访客"],
    ["fast", "轻量模型路由", "暂停后闲聊走主模型"],
    ["embedding", "记忆语义向量", "暂停本机或远程向量模型，保留本地词项检索"],
    ["media", "媒体服务", "语音识别、朗读和图片生成"],
    ["mcp", "MCP 扩展", "仅限主人私聊的白名单工具"],
    ["reminders", "定时提醒", "恢复后按顺序投递逾期提醒"]
];
const errors = ["media_error", "failed", "send_error", "model_error", "uncertain"];
const stamp = epoch => new Date(epoch * 1000).toLocaleTimeString("zh-CN", {hour12: false});
const date = epoch => new Date(epoch * 1000).toLocaleString("zh-CN", {hour12: false});
const seconds = ms => (ms / 1000).toFixed(2);
function el(tag, text, cls) {
    const node = document.createElement(tag);
    if (text !== undefined) node.textContent = text;
    if (cls) node.className = cls;
    return node;
}
function badge(code) {
    return el("span", statuses[code] || code, "badge " + (errors.includes(code) ? "bad" :
        ["ok", "sent"].includes(code) ? "good" : ""));
}
function table(id, heads, rows) {
    const root = $(id);
    if (!rows.length) {
        root.replaceChildren(el("div", "暂无记录", "empty"));
        return;
    }
    const grid = el("table"), header = grid.createTHead().insertRow(), body = grid.createTBody();
    heads.forEach(text => header.append(el("th", text)));
    for (const cells of rows) {
        const row = body.insertRow();
        for (const value of cells) {
            const cell = row.insertCell();
            cell.dataset.label = heads[cell.cellIndex];
            if (value instanceof Node) cell.append(value);
            else {
                cell.textContent = value;
                if (String(value).length > 26) cell.className = "wraptext";
            }
        }
    }
    root.replaceChildren(grid);
}
function chart() {
    if (!state || $("#overview").hidden) return;
    const node = $("#chart"), ctx = node.getContext("2d"), dpr = window.devicePixelRatio || 1;
    const w = node.clientWidth, h = node.clientHeight, left = 38, bottom = h - 30;
    node.width = w * dpr;
    node.height = h * dpr;
    ctx.scale(dpr, dpr);
    const values = state.traces.slice(0, 40).reverse();
    const peak = Math.max(0.04, ...values.map(v => v.total / 1000));
    const step = peak < 1 ? .04 : peak < 10 ? .4 : 4;
    const max = step * Math.ceil(peak / step);
    ctx.font = '12px "Segoe UI", "Microsoft YaHei", sans-serif';
    ctx.fillStyle = "#627670";
    for (let i = 0; i <= 4; i++) {
        const y = bottom - i * (bottom - 14) / 4;
        ctx.fillText(+(max * i / 4).toFixed(2), 0, y + 4);
        ctx.beginPath();
        ctx.strokeStyle = "#e7eee8";
        ctx.moveTo(left, y);
        ctx.lineTo(w - 6, y);
        ctx.stroke();
    }
    if (!values.length) {
        ctx.fillText("收到消息后会显示耗时趋势", Math.max(left, w / 2 - 65), 90);
        return;
    }
    const x = i => left + (w - left - 10) * i / Math.max(1, values.length - 1);
    const y = item => bottom - item.total / (1000 * max) * (bottom - 14);
    ctx.beginPath();
    values.forEach((item, i) => ctx.lineTo(x(i), y(item)));
    ctx.strokeStyle = "#19785f";
    ctx.lineWidth = 2.2;
    ctx.stroke();
    const gradient = ctx.createLinearGradient(0, 0, 0, bottom);
    gradient.addColorStop(0, "#44af8542");
    gradient.addColorStop(1, "#44af8505");
    ctx.lineTo(x(values.length - 1), bottom);
    ctx.lineTo(left, bottom);
    ctx.fillStyle = gradient;
    ctx.fill();
    values.forEach((item, i) => {
        ctx.fillStyle = errors.includes(item.status) ? "#d3542b" : "#19785f";
        ctx.beginPath();
        ctx.arc(x(i), y(item), 3, 0, Math.PI * 2);
        ctx.fill();
    });
    ctx.fillStyle = "#627670";
    ctx.fillText(stamp(values[0].created), left, h - 5);
    if (values.length > 1) ctx.fillText(stamp(values.at(-1).created), w - 55, h - 5);
}
function metrics(id, items) {
    $(id).replaceChildren(...items.map(([title, value, unit, note]) => {
        const card = el("div", undefined, "metric"), number = el("strong", value);
        number.append(el("small", unit));
        card.append(el("div", title, "label"), number, el("p", note));
        return card;
    }));
}
function overview() {
    const data = state.traces;
    const latency = data.map(t => t.total).sort((a, b) => a - b);
    const p95 = latency[Math.ceil(latency.length * .95) - 1];
    const failed = data.filter(t => errors.includes(t.status)).length;
    metrics("#stats", [
        ["请求总数", data.length, "次", "最近 200 次请求"],
        ["P95 响应耗时", data.length ? seconds(p95) : "—", "秒", "从收消息到处理结束"],
        ["异常请求", failed, "次", "模型、处理或发送失败"],
        ["待发提醒", state.pending, "条", state.paused.includes("reminders") ? "提醒已暂停" : "等待到期投递"]
    ]);
    const routes = new Map();
    data.forEach(r => routes.set(r.route, 1 + (routes.get(r.route) || 0)));
    const list = $("#routes");
    list.replaceChildren();
    if (!routes.size) list.append(el("div", "暂无路由记录", "empty"));
    [...routes].sort((a, b) => b[1] - a[1]).forEach(([route, count]) => {
        const div = el("div", undefined, "route"), label = el("div", names[route] || route, "item");
        label.append(el("b", count));
        const meter = el("meter");
        meter.max = data.length;
        meter.value = count;
        meter.setAttribute("aria-label", route);
        div.append(label, meter);
        list.append(div);
    });
    chart();
    table("#recent", ["时间", "渠道", "路由", "模型请求", "工具调用", "总耗时", "状态"],
        data.slice(0, 6).map(t => [stamp(t.created), t.channel === "group" ? "群聊" : "私聊",
            names[t.route] || t.route, t.rounds, t.tools.length, seconds(t.total) + " 秒", badge(t.status)]));
}
const intentLabels = {
    chat: "闲聊", ask: "问答", resource: "外部资源", history: "查群记录", digest: "群聊总结",
    draw: "绘图", reminder: "提醒", plan: "规划", mcp: "MCP", required: "需要", optional: "可选",
    none: "无需", forbidden: "禁止", text: "文字", voice: "语音", read: "念台词", replay: "读上条",
    image: "图片", tts_fallback: "合成失败转文字", neutral: "平常", sad: "低落", angry: "生气",
    anxious: "焦虑", happy: "开心", short: "简短", normal: "正常", detailed: "详细",
    ok: "已识别", timeout: "超时", invalid: "格式错误", paused: "已暂停", uncertain: "把握不足",
    not_addressed: "未向我提问", network_guard: "联网限制", tool_scope: "工具范围",
    voice_unavailable: "语音不可用", reply_mode: "回复调整", bot: "在问我",
    other: "在问别人", unknown: "指向不明",
    unavailable: "模型未配置", network: "连接异常", busy: "繁忙", skipped: "跳过", "-": "—"
};
function intents() {
    const rows = state.traces.filter(t => t.decision);
    const label = x => intentLabels[x] || statuses[x] || x;
    const used = t => t.tools.some(([x]) => x === "web_search");
    const fallback = t => t.decision.status !== "ok" || t.decision.outcome === "tts_fallback";
    const times = rows.map(t => t.decision.elapsed).sort((a, b) => a - b);
    const p95 = times[Math.ceil(times.length * .95) - 1];
    metrics("#intentStats", [
        ["判断次数", rows.length, "次", "最近 200 条请求中"],
        ["P95 识别耗时", p95 ?? "—", "毫秒", "计入请求准备时间"],
        ["调用搜索", rows.filter(used).length, "次", "含失败的检索"],
        ["已标记误判", rows.filter(t => t.decision.flagged).length, "次", "仅供人工复查"]
    ]);
    const filters = {search: used, voice: t => t.decision.reply !== "text", fallback,
        flagged: t => t.decision.flagged, followup: t => t.decision.followup};
    const select = filters[$("#intentFilter").value] || (() => true);
    const pair = (line, detail) => {
        const cell = el("div", line);
        cell.append(el("small", detail));
        return cell;
    };
    const change = (raw, applied) => raw && raw !== applied ?
        label(raw) + " → " + label(applied) : label(applied);
    $("#intentNote").textContent = "箭头表示模型建议经权限或策略调整后的结果。首条回执从收到消息开始计时。仅保存判断和耗时。";
    table("#decisions", ["请求", "意图", "识别耗时", "联网", "回复方式", "投递结果", "复查"],
        rows.filter(select).map(t => {
            const d = t.decision;
            const flag = el("button", d.flagged ? "取消标记" : "标记误判");
            flag.setAttribute("aria-pressed", Boolean(d.flagged));
            flag.onclick = () => sync({action: "flag_intent", id: t.id, flagged: !d.flagged});
            const detail = d.status === "ok" ? d.confidence + "% · " + label(d.status) : label(d.status);
            return [pair("#" + t.id + (t.channel === "group" ? " 群聊" : " 私聊"), stamp(t.created)),
                pair(change(d.proposed_intent, d.intent) + (d.combined ? " + 提醒" : ""),
                    d.candidate ? label(d.target) : (d.followup ? "追问 · " : "") + label(d.emotion) + " · " + label(d.length)),
                pair(d.elapsed + " ms", detail),
                pair(change(d.proposed_search, d.search), used(t) ? "已调用" : "未调用"),
                pair(change(d.proposed_reply, d.reply), label(d.reason || "-")),
                pair(label(d.outcome), d.first_delivery >= 0 ? "首条 " + d.first_delivery + " ms" : statuses[t.status] || t.status), flag];
        }));
}
function traces() {
    const filter = $("#filter").value;
    const data = state.traces.filter(t => filter === "all" || filter === "errors" && errors.includes(t.status)
        || filter === "tools" && t.tools.length || filter === "group" && t.channel === "group");
    table("#requests", ["编号", "时间", "路由", "状态", "防抖", "排队", "准备", "首字", "模型", "发送", "总计", "工具及耗时"],
        data.map(t => [t.id, stamp(t.created), names[t.route] || t.route, badge(t.status), t.debounce,
            t.queue, t.prep, t.first_delta < 0 ? "—" : t.first_delta, t.model, t.send, t.total,
            t.tools.map(([name, ms]) => name + " " + ms).join(" · ") || "—"]));
}
function action(label, body, question) {
    const button = el("button", label);
    button.onclick = () => {
        $("#confirm-text").textContent = question;
        dialog.returnValue = "";
        dialog.onclose = () => { if (dialog.returnValue === "yes") sync(body); };
        dialog.showModal();
    };
    return button;
}
function work() {
    table("#tasks", ["编号", "到期时间", "用户", "会话", "内容", "状态", "操作"],
        state.tasks.map(t => [t.id, date(t.due), t.user_id, t.group_id ? "群 " + t.group_id : "私聊",
            t.content, badge(t.state), t.state === "pending" ?
                action("取消", {action: "cancel", id: t.id}, "取消待发提醒 #" + t.id + "？") : "—"]));
}
function control() {
    const root = $("#switches");
    if (!root.children.length) {
        for (const [name, label, description] of controls) {
            const row = el("div", undefined, "item"), detail = el("div", label);
            detail.append(el("small", description));
            const button = el("button");
            button.id = "toggle-" + name;
            button.setAttribute("role", "switch");
            button.setAttribute("aria-label", label);
            button.onclick = () => sync({action: "switch", name, paused: !state.paused.includes(name)});
            row.append(detail, button);
            root.append(row);
        }
    }
    for (const [name] of controls) $("#toggle-" + name).setAttribute("aria-checked", !state.paused.includes(name));
    const models = $("#models");
    models.replaceChildren();
    for (const [key, value] of [...Object.entries(state.models), ["MCP", state.mcp.join("、")]]) {
        const row = el("div", names[key] || key, "item");
        row.append(el("b", value || "未配置"));
        models.append(row);
    }
}
function render() {
    const page = (nav.find(a => a.hash === location.hash) || nav[0]);
    nav.forEach(a => a.classList.toggle("active", a === page));
    document.querySelectorAll("section").forEach(s => s.hidden = "#" + s.id !== page.hash);
    $("h1").textContent = page.textContent;
    document.title = "Qlume · " + page.textContent;
    if (!state) return;
    $("#health").className = "badge " + (state.online ? "good" : "");
    $("#health").textContent = state.online ? "网关在线" : "网关离线";
    $("#storage").textContent = "长期记忆 " + state.memory + " 条";
    $("#updated").textContent = "更新于 " + new Date().toLocaleTimeString("zh-CN", {hour12: false});
    ({overview, traces, intents, work, control})[page.hash.slice(1)]();
}
async function request(body) {
    const headers = {Authorization: "Bearer " + sessionStorage.getItem("qlume-token")};
    if (body) headers["Content-Type"] = "application/json";
    const response = await fetch(body ? "/api/change" : "/api/state", {
        method: body ? "POST" : "GET", headers, body: body ? JSON.stringify(body) : undefined
    });
    if (!response.ok) throw new Error(response.status === 401 ? "链接已失效，请重新打开 admin.cmd 生成的访问链接。" :
        response.status === 409 ? "记录已变更，请刷新后再试。" : "暂时无法读取数据库，请检查 Qlume 是否已启动。");
    return response.json();
}
async function sync(body) {
    if (busy) {
        if (body) setTimeout(() => sync(body), 200);
        return;
    }
    busy = true;
    $("#refresh").disabled = true;
    try {
        if (body) await request(body);
        const next = await request();
        const changed = !state || $("aside").hidden === false ||
            JSON.stringify({...state, updated: 0}) !== JSON.stringify({...next, updated: 0});
        state = next;
        $("aside").hidden = true;
        if (changed) render();
        else $("#updated").textContent = "更新于 " + new Date().toLocaleTimeString("zh-CN", {hour12: false});
    } catch (error) {
        $("aside").textContent = error.message;
        $("aside").hidden = false;
        $("#health").className = "badge bad";
        $("#health").textContent = "更新失败";
    } finally {
        busy = false;
        $("#refresh").disabled = false;
    }
}
$("#refresh").onclick = () => sync();
$("#intentFilter").onchange = () => state && intents();
$("#filter").onchange = () => state && traces();
window.addEventListener("hashchange", render);
window.addEventListener("resize", chart);
setInterval(() => { if (!document.hidden && !dialog.open) sync(); }, 5000);
render();
sync();
