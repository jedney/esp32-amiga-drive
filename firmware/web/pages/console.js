// Console: the drive's log, live (history from GET /api/log, then the WebSocket's `log` frames, or
// polling while it's down), with source, level and text filters; a command line in the style of the
// AmigaShell (history, Tab completion); buttons for the commands the firmware offers to the web;
// and a searchable list of every command.
import Page from './page.js';
import * as ws from '../core/ws.js';
import { patch } from '../core/api.js';
import { esc, requester, toast } from '../core/ui.js';

const KEEP = 5000;            // lines held in this browser
const ROW = 20;               // px per log line (var(--line))
const HISTORY_KEY = 'ard.history', HISTORY_MAX = 100;
const SOURCES = [
  { id: 'console', label: 'Console', tip: 'Messages from the drive\'s console: commands and what they print.' },
  { id: 'evt', label: 'Drive events', tip: 'Each drive operation: seeks, reads, writes, disk changes (when "Drive operations" is on).' },
  { id: 'sys', label: 'System', tip: 'Messages from the drive\'s operating system and drivers.' },
  { id: 'web', label: 'Web', tip: 'Commands typed on this page or another browser.' },
];
const LEVELS = [
  { value: 'all', label: 'All', tip: 'Every line.' },
  { value: 'warn', label: 'Warnings', tip: 'Errors and warnings only.' },
  { value: 'err', label: 'Errors', tip: 'Errors only.' },
];
const TRACE = [
  { value: 'off', label: 'Off', tip: 'No drive operations in the log.' },
  { value: 'on', label: 'Drive operations', tip: 'Every seek, read, write and disk change, but not the emulator\'s constant checks for a disk.' },
  { value: 'all', label: 'Everything', tip: 'Every operation, including the emulator\'s checks for a disk several times a second.' },
];
// Buttons for commands flagged WEB: a friendlier label, and the line to run.
const ACTIONS = {
  sync: { label: 'Save now', line: 'sync' },
  seed: { label: 'Restore the test disks', line: 'seed force',
          confirm: 'Put the two test disks (test_a and test_b) back as new? Any changes on them are lost.' },
  reload: { label: 'Reload collections', line: 'reload' },
  status: { label: 'Status', line: 'status' },
  adf: { label: 'Disk contents', line: 'adf' },
};

const isWarn = l => l.lvl === 'E' || l.lvl === 'W' || /(^|\s)! /.test(l.text);
const isErr = l => l.lvl === 'E';
const evtClass = t => (/READFLUX/.test(t) ? 'read' : /WRITEFLUX|ERASEFLUX|FLUSH/.test(t) ? 'write' : /SEEK|HEAD|NOCLICK/.test(t) ? 'seek' : '');

function loadHistory() {
  try { return JSON.parse(localStorage.getItem(HISTORY_KEY)) || []; } catch { return []; }
}
function saveHistory(h) {
  try { localStorage.setItem(HISTORY_KEY, JSON.stringify(h.slice(-HISTORY_MAX))); } catch { /* private mode */ }
}

export default class ConsolePage extends Page {
  lines = [];         // {seq, ms, src, lvl, text} or {gap: true}
  last = 0;           // highest seq held
  paused = false;
  srcOn = new Set(SOURCES.map(s => s.id));
  level = 'all';
  text = '';
  commands = [];
  history = loadHistory();
  hpos = -1;

  render(root) {
    root.innerHTML = `
      <div class="log-tools">
        <div class="btn-row src-chips" role="group" aria-label="Sources">${SOURCES.map(s =>
          `<button type="button" class="btn src" data-src="${s.id}" aria-pressed="true" data-tip="${esc(s.tip)} Click to hide or show them.">${esc(s.label)}</button>`).join('')}</div>
        <div class="btn-row">
          <ard-cycle class="level" label="Show" tip="Which lines to show."></ard-cycle>
          <search><input type="search" class="filter" placeholder="Filter" aria-label="Filter the log" data-tip="Type a word to show only lines that contain it."></search>
        </div>
        <div class="btn-row">
          <ard-button class="pause" tip="Stop following new lines, so you can read. New lines are still kept.">Pause</ard-button>
          <ard-button class="clear" tip="Empty this view. Only this browser: the drive keeps its log.">Clear view</ard-button>
          <a class="btn download" href="#" download="amiga-drive-log.txt" data-tip="Save the lines held in this browser as a text file.">Download log</a>
          <span class="trace-wrap"><span class="muted">Drive operations:</span> <ard-cycle class="trace" label="Drive operations in the log"
            tip="Whether each drive operation goes in the log (setting log.trace)."></ard-cycle></span>
        </div>
      </div>
      <div class="log-view" tabindex="0" role="log" aria-label="The drive's log" data-tip-ok><div class="log-pad"></div><div class="log-lines"></div></div>
      <p class="log-status muted"></p>

      <section class="shell"><h2>Command line</h2>
        <form class="cmdline"><label for="cmd-in" class="prompt">1&gt;</label>
          <input id="cmd-in" class="cmd" autocomplete="off" autocapitalize="off" spellcheck="false" enterkeyhint="send"
            placeholder="Type a command, e.g. status" data-tip="Type a console command and press Enter. ↑ and ↓ go through earlier commands, Tab completes a name.">
          <ard-button type="submit" tip="Run the command.">Run</ard-button></form>
        <div class="transcript" aria-live="polite"></div>
      </section>

      <section class="actions"><h2>Actions</h2><div class="action-groups"><p class="muted">Loading…</p></div></section>

      <details class="cmd-help"><summary data-tip="Every console command, with what it does.">All commands</summary>
        <search><input type="search" class="help-filter" placeholder="Search commands" aria-label="Search commands" data-tip="Type part of a command's name or description."></search>
        <dl class="help-list"></dl>
      </details>`;
    this.root = root;
    const $ = s => root.querySelector(s);
    this.$ = $;
    this.view = $('.log-view');

    for (const b of root.querySelectorAll('.src')) {
      b.addEventListener('click', () => {
        const on = b.getAttribute('aria-pressed') !== 'true';
        b.setAttribute('aria-pressed', String(on));
        on ? this.srcOn.add(b.dataset.src) : this.srcOn.delete(b.dataset.src);
        this.refilter();
      });
    }
    const level = $('.level');
    level.options = LEVELS;
    level.value = 'all';
    level.addEventListener('change', () => { this.level = level.value; this.refilter(); });
    $('.filter').addEventListener('input', e => { this.text = e.target.value.trim().toLowerCase(); this.refilter(); });
    $('.pause').addEventListener('click', () => this.setPaused(!this.paused));
    $('.clear').addEventListener('click', () => { this.lines = []; this.refilter(); });
    $('.download').addEventListener('click', e => this.download(e));
    const trace = $('.trace');
    trace.options = TRACE;
    trace.addEventListener('change', async () => {
      try { await patch('/api/settings', { 'log.trace': trace.value }); } catch (err) { toast(err.message, { level: 'error' }); }
    });
    this.view.addEventListener('scroll', () => {
      this.drawLines();
      const atEnd = this.view.scrollTop + this.view.clientHeight >= this.view.scrollHeight - ROW;
      if (this.userScrolled() && atEnd === this.paused) this.setPaused(!atEnd);  // scrolled up: pause; back to the end: follow
    }, { passive: true });
    this.view.addEventListener('wheel', () => { this.wheelAt = performance.now(); }, { passive: true });
    this.view.addEventListener('touchmove', () => { this.wheelAt = performance.now(); }, { passive: true });

    $('.cmdline').addEventListener('submit', e => { e.preventDefault(); this.runLine($('.cmd').value); });
    $('.cmd').addEventListener('keydown', e => this.cmdKey(e));
    $('.help-filter').addEventListener('input', () => this.drawHelp());
    $('.help-list').addEventListener('click', e => {
      const b = e.target.closest('button[data-name]');
      if (!b) return;
      const c = this.commands.find(x => x.name === b.dataset.name);
      const inp = $('.cmd');
      inp.value = c.name + (c.usage ? ' ' : '');
      inp.focus();
    });

    // New lines arrive even while the page is hidden, so coming back shows everything.
    ws.on('log', m => this.addLines(m.lines || [], m.gap));
    ws.on('open', () => this.catchUp());
  }

  async onShow() {
    this.watch('rev.settings', () => this.loadTrace());
    if (!this.loaded) {
      this.loaded = true;
      await this.catchUp();
      this.loadCommands();
    } else {
      this.drawLines(true);
    }
    // Without a WebSocket (it's reconnecting, or the mock server), poll for new lines.
    this.poll = setInterval(() => { if (!ws.isOpen()) this.catchUp(); }, 1500);
    this.dateBase();
  }

  onHide() { clearInterval(this.poll); }

  // ---------------------------------------------------------------- log
  async dateBase() {
    try {
      const i = await this.api.get('/api/info');
      this.bootEpoch = i.timeValid ? Date.parse(i.time) - i.uptimeS * 1000 : null;
    } catch { this.bootEpoch = null; }
    this.drawLines(true);
  }

  /** Fetches the lines after the newest held (all of them the first time). */
  async catchUp() {
    if (this.fetching) return;
    this.fetching = true;
    try {
      for (let i = 0; i < 8; i++) {
        const r = await this.api.get(`/api/log?since=${this.last}&max=32768`);
        if (r.gap && this.last && r.lines.length && r.lines[0].seq <= this.last) this.last = 0;  // the drive restarted
        this.addLines(r.lines, r.gap && this.last > 0);
        if (r.last >= r.newest || !r.lines.length) break;
      }
    } catch { /* offline: the Guru band says so */ } finally {
      this.fetching = false;
    }
  }

  addLines(lines, gap) {
    if (gap) this.lines.push({ gap: true });
    let added = gap;
    for (const l of lines) {
      if (l.seq <= this.last) continue;
      this.lines.push(l);
      this.last = l.seq;
      added = true;
    }
    if (!added) return;
    if (this.lines.length > KEEP) this.lines.splice(0, this.lines.length - KEEP);
    this.refilter();
  }

  shown(l) {
    if (l.gap) return true;
    if (!this.srcOn.has(l.src)) return false;
    if (this.level === 'err' && !isErr(l)) return false;
    if (this.level === 'warn' && !isWarn(l)) return false;
    return !this.text || l.text.toLowerCase().includes(this.text);
  }

  refilter() {
    this.view_ = this.lines.filter(l => this.shown(l));
    if (!this.root?.isConnected) return;
    this.drawLines(true);
  }

  time(l) {
    if (this.bootEpoch) {
      const d = new Date(this.bootEpoch + l.ms);
      return d.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit', second: '2-digit', hour12: false });
    }
    const s = Math.floor(l.ms / 1000);
    return `${String(Math.floor(s / 3600)).padStart(2, '0')}:${String(Math.floor(s / 60) % 60).padStart(2, '0')}:${String(s % 60).padStart(2, '0')}`;
  }

  /** Draws the visible lines (virtual scrolling); follows the end unless paused. */
  drawLines(follow = false) {
    const v = this.view_ || [];
    const pad = this.root.querySelector('.log-pad'), box = this.root.querySelector('.log-lines');
    pad.style.height = `${v.length * ROW}px`;
    if (follow && !this.paused) this.view.scrollTop = this.view.scrollHeight;
    const top = this.view.scrollTop, h = this.view.clientHeight || 400;
    const from = Math.max(0, Math.floor(top / ROW) - 10), to = Math.min(v.length, Math.ceil((top + h) / ROW) + 10);
    let html = '';
    for (let i = from; i < to; i++) {
      const l = v[i];
      if (l.gap) { html += `<div class="ln gap">Some lines were skipped because the drive was busy.</div>`; continue; }
      const cls = l.src === 'evt' ? evtClass(l.text) : isErr(l) ? 'err' : isWarn(l) ? 'warn' : '';
      html += `<div class="ln ${cls}"><span class="t">${this.time(l)}</span><span class="s s-${esc(l.src)}">${esc(l.src)}</span><span class="x">${esc(l.text)}</span></div>`;
    }
    box.style.transform = `translateY(${from * ROW}px)`;
    box.innerHTML = html;
    const s = this.root.querySelector('.log-status');
    s.textContent = `${v.length} of ${this.lines.filter(l => !l.gap).length} lines shown${this.paused ? ' · paused' : ''}.`;
  }

  userScrolled() { return performance.now() - (this.wheelAt || 0) < 500; }

  setPaused(p) {
    this.paused = p;
    const b = this.$('.pause');
    b.label = p ? 'Resume' : 'Pause';
    b.setAttribute('tip', p ? 'Follow new lines again, scrolling to the end.' : 'Stop following new lines, so you can read. New lines are still kept.');
    this.drawLines(!p);
  }

  download(e) {
    const text = this.lines.map(l => (l.gap ? '(some lines were skipped)' : `${this.time(l)} ${l.src.padEnd(7)} ${l.text}`)).join('\n') + '\n';
    const a = e.currentTarget;
    URL.revokeObjectURL(a.href);
    a.href = URL.createObjectURL(new Blob([text], { type: 'text/plain' }));
  }

  async loadTrace() {
    try {
      const s = await this.api.get('/api/settings');
      const t = s.settings.find(x => x.key === 'log.trace');
      if (t) this.$('.trace').value = t.value;
    } catch { /* keep what it shows */ }
  }

  // ---------------------------------------------------------------- command line
  async loadCommands() {
    try {
      this.commands = (await this.api.get('/api/console/commands')).commands;
    } catch (e) {
      this.$('.action-groups').innerHTML = `<p>${esc(e.message)}</p>`;
      return;
    }
    this.drawActions();
    this.drawHelp();
  }

  drawActions() {
    const web = this.commands.filter(c => c.flags.web);
    const groups = [...new Set(web.map(c => c.group))];
    const box = this.$('.action-groups');
    box.innerHTML = groups.map(g => `<div class="action-group"><h3>${esc(g[0].toUpperCase() + g.slice(1))}</h3><div class="btn-row">${
      web.filter(c => c.group === g).map(c => {
        const a = ACTIONS[c.name] || { label: c.name, line: c.name };
        return `<ard-button data-name="${esc(c.name)}" ${c.flags.danger ? 'danger' : ''} tip="${esc(c.tip)}">${esc(a.label)}</ard-button>`;
      }).join('')}</div></div>`).join('') || '<p class="muted">No actions.</p>';
    box.addEventListener('click', async e => {
      const b = e.target.closest('ard-button[data-name]');
      if (!b) return;
      const c = this.commands.find(x => x.name === b.dataset.name);
      const a = ACTIONS[c.name] || { label: c.name, line: c.name };
      if (c.usage.startsWith('<')) {  // needs arguments: let the user finish the line
        const inp = this.$('.cmd');
        inp.value = `${a.line} `;
        inp.focus();
        return;
      }
      if (c.flags.danger && !await requester({ title: a.label, text: a.confirm || `${c.tip} Go ahead?`, danger: true,
                                                ok: a.label, okTip: c.tip })) return;
      b.busy = true;
      try { await this.runLine(a.line, false); } finally { b.busy = false; }
    });
  }

  drawHelp() {
    const q = this.$('.help-filter').value.trim().toLowerCase();
    const list = this.commands.filter(c => !q || `${c.name} ${c.usage} ${c.help} ${c.tip}`.toLowerCase().includes(q));
    this.$('.help-list').innerHTML = list.map(c => `<dt><button type="button" class="btn" data-name="${esc(c.name)}"
        data-tip="Put '${esc(c.name)}' on the command line.">${esc(c.name)}</button> <code>${esc(c.usage)}</code></dt>
      <dd>${esc(c.help)}<br><span class="muted">${esc(c.tip)}</span></dd>`).join('') || '<dd class="muted">No command matches.</dd>';
  }

  cmdKey(e) {
    const inp = e.target;
    if (e.key === 'ArrowUp' || e.key === 'ArrowDown') {
      if (!this.history.length) return;
      e.preventDefault();
      if (this.hpos < 0) this.hpos = this.history.length;
      this.hpos = Math.max(0, Math.min(this.history.length, this.hpos + (e.key === 'ArrowUp' ? -1 : 1)));
      inp.value = this.history[this.hpos] ?? '';
    } else if (e.key === 'Tab' && !e.shiftKey && inp.value && !inp.value.includes(' ')) {
      e.preventDefault();
      const word = inp.value.toLowerCase();
      const m = this.commands.map(c => c.name).filter(n => n.startsWith(word));
      if (m.length === 1) {
        inp.value = m[0] + ' ';
      } else if (m.length > 1) {
        let p = m[0];
        for (const n of m) while (!n.startsWith(p)) p = p.slice(0, -1);
        inp.value = p;
        this.addOutput(null, m.join('  '));
      }
    }
  }

  async runLine(line, fromInput = true) {
    line = line.trim();
    if (!line) return;
    if (fromInput) {
      if (this.history[this.history.length - 1] !== line) this.history.push(line);
      if (this.history.length > HISTORY_MAX) this.history.splice(0, this.history.length - HISTORY_MAX);
      saveHistory(this.history);
      this.hpos = -1;
      this.$('.cmd').value = '';
    }
    const entry = this.addOutput(line, '…');
    try {
      const r = await ws.cmd(line, 40000);
      entry.querySelector('pre').textContent = (r.text || '').replace(/\n$/, '') || (r.ok ? '(done)' : '');
      if (!r.ok) entry.classList.add('bad');
    } catch (err) {
      entry.querySelector('pre').textContent = err.message;
      entry.classList.add('bad');
    }
  }

  addOutput(line, text) {
    const t = this.$('.transcript');
    const div = document.createElement('div');
    div.className = 'entry';
    div.innerHTML = `${line === null ? '' : `<div class="echo">1&gt; ${esc(line)}</div>`}<pre></pre>`;
    div.querySelector('pre').textContent = text;
    t.prepend(div);
    while (t.children.length > 30) t.lastElementChild.remove();
    return div;
  }
}
