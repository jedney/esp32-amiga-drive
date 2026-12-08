// About: the firmware version, the drive's health (live), and the licences of what's inside.
import Page from './page.js';
import { esc, formatBytes, formatDuration, requester, toast } from '../core/ui.js';
import { showWizard } from '../core/wizard.js';
import { href } from '../core/router.js';

const REPO = 'https://github.com/jedney/esp32-amiga-drive';

// What the firmware and this page are built from. Features that add a component add it here.
const LICENCES = [
  { name: 'Greaseweazle firmware', what: 'the USB stack and the protocol the drive speaks', by: 'Keir Fraser', licence: 'Unlicense', url: 'https://github.com/keirf/greaseweazle-firmware' },
  { name: 'Topaz Unicode', what: 'the font of the Workbench themes, made from the Amiga Kickstart 1.3 Topaz font', by: 'Screwtape', licence: 'ISC', url: 'https://gitlab.com/Screwtapello/topaz-unicode' },
  { name: 'DejaVu Sans', what: 'the font of the AmigaOS 4.1 theme', by: 'the DejaVu fonts team; Bitstream; Tavmjong Bah', licence: 'Bitstream Vera and Arev licences', url: 'https://dejavu-fonts.github.io' },
  { name: 'ESP-IDF', what: 'the operating system and drivers', by: 'Espressif Systems', licence: 'Apache-2.0', url: 'https://github.com/espressif/esp-idf' },
  { name: 'ArduinoJson', what: 'reading and writing settings', by: 'Benoît Blanchon', licence: 'MIT', url: 'https://arduinojson.org' },
  { name: 'esp_littlefs and LittleFS', what: 'the drive\'s internal storage', by: 'Brian Pugh; Arm Limited', licence: 'MIT; BSD-3-Clause', url: 'https://github.com/joltwallet/esp_littlefs' },
  { name: 'led_strip, mdns', what: 'the status light, and the name amigadrive.local', by: 'Espressif Systems', licence: 'Apache-2.0', url: 'https://components.espressif.com' },
];

const row = (k, v, id = '') => `<dt>${esc(k)}</dt><dd${id ? ` data-k="${id}"` : ''}>${v}</dd>`;

export default class AboutPage extends Page {
  render(root) {
    root.innerHTML = `
      <section><h2>Retro Amiga Drive</h2>
        <p>A Commodore A1011-style floppy drive for WinUAE and Amiberry: it holds your Amiga disk images and
        shows them to the emulator as a real Greaseweazle floppy controller.</p>
        <p><a href="${REPO}" target="_blank" rel="noopener" data-tip="The drive's source code, 3D models and documentation (opens in a new tab; needs the internet).">The project on GitHub</a></p>
      </section>
      <section><h2>This drive</h2><dl class="facts info"><dd class="muted">Loading…</dd></dl></section>
      <section><h2>Health</h2><dl class="facts health"></dl>
        <div class="btn-row">
          <ard-button class="restart" tip="Restart the drive. Disk changes are saved first; the emulator loses the drive for about 10 seconds.">Restart</ard-button>
          <ard-button class="wizard" tip="Open the first-time setup again: join a Wi-Fi network step by step.">Run setup again</ard-button>
        </div></section>
      <section><h2>Software catalogue</h2>
        <p class="muted">The drive carries a list of Amiga software, so it can recognise your disk images and suggest titles.</p>
        <dl class="facts catalogue"><dd class="muted">Loading…</dd></dl></section>
      <section><h2>Licences</h2>
        <p class="muted">The drive is built from these, and thanks their authors.</p>
        <dl class="facts">${LICENCES.map(l => row(l.name,
          `${esc(l.what)}. ${esc(l.by)}, ${esc(l.licence)}. <a href="${l.url}" target="_blank" rel="noopener" data-tip="Where ${esc(l.name)} comes from (opens in a new tab; needs the internet).">Source</a>`)).join('')}</dl>
      </section>`;
    this.root = root;
    root.querySelector('.wizard').addEventListener('click', () => showWizard());
    root.querySelector('.restart').addEventListener('click', () => this.restart());
  }

  async restart() {
    if (!await requester({ title: 'Restart', ok: 'Restart', okTip: 'Restart the drive now.',
      text: 'Restart the drive now? Disk changes are saved first. The emulator loses the drive for about 10 seconds, and this page reconnects by itself.' })) return;
    const b = this.root.querySelector('.restart');
    b.busy = true;
    try {
      toast((await this.api.post('/api/system/restart', {}, { timeout: 40000 })).message);
    } catch (e) {
      toast(e.message, { level: 'error' });
    } finally {
      b.busy = false;
    }
  }

  // The catalogue's state and where its data comes from (the attribution its sources ask for).
  async showCatalogue() {
    const el = this.root.querySelector('.catalogue');
    let c;
    try {
      c = await this.api.get('/api/catalogue');
    } catch (e) {
      el.innerHTML = `<dd>${esc(e.message)}</dd>`;
      return;
    }
    const n = v => Number(v || 0).toLocaleString();
    const state = c.present
      ? `${esc(n(c.records))} titles and ${esc(n(c.disks))} known disks` +
        (c.buildDate ? ` <span class="muted">(built ${esc(new Date(c.buildDate).toLocaleDateString())})</span>` : '')
      : `Not installed <span class="muted">(${esc(c.reason || 'unknown')})</span>`;
    const sources = (c.attribution || []).map(a => row(a.role,
      `${esc(a.name)}. <a href="${esc(a.url)}" target="_blank" rel="noopener" data-tip="The ${esc(a.name)} website (opens in a new tab; needs the internet).">Website</a>`));
    el.innerHTML = [row('Catalogue', state), ...sources].join('');
  }

  async onShow() {
    const info = this.root.querySelector('.info');
    try {
      const i = await this.api.get('/api/info');
      this.clockBase = i.timeValid ? Date.parse(i.time) - performance.now() : null;
      info.innerHTML = [
        row('Firmware', `${esc(i.fw)} <span class="muted">(built ${esc(i.buildDate)})</span>`),
        row('ESP-IDF', esc(i.idf)),
        row('Chip', esc(i.chip)),
        row('USB serial number', esc(i.serial)),
        row('Wi-Fi MAC address', esc(i.mac)),
        row('Firmware slot', `${esc(i.partitions?.running)} <span class="muted">(an update goes to ${esc(i.partitions?.next)})</span>`),
        row('Other slot', i.ota?.other?.valid ? `firmware ${esc(i.ota.other.version)}` : 'empty'),
        ...(i.ota?.rolledBack ? [row('Last update', `${esc(i.ota.rolledBack.version)} didn't start properly, so the drive went back to ${esc(i.fw)}.
          <a href="${href('/maintenance')}" data-tip="Firmware updates, backups and restarts.">Maintenance</a>`)] : []),
      ].join('');
    } catch (e) {
      info.innerHTML = `<dd>${esc(e.message)}</dd>`;
    }
    this.showCatalogue();
    this.watch('catalogue', () => this.showCatalogue(), { now: false });
    const health = this.root.querySelector('.health');
    const draw = () => {
      const s = this.store.get('sys') || {}, n = this.store.get('net') || {};
      const wifi = n.state === 'connected'
        ? `${esc(n.ssid)}, signal ${esc(n.rssi)} dBm on channel ${esc(n.channel)}, address ${esc(n.ip)}`
        : n.ap?.up ? `Setup network ${esc(n.ap.ssid)} (${esc(n.ap.ip)}), ${n.ap.clients ?? 0} connected` : esc(n.state || 'unknown');
      health.innerHTML = [
        row('Running for', esc(formatDuration(s.uptimeS))),
        row('Free memory', `${esc(formatBytes(s.heapFree))} <span class="muted">(lowest ${esc(formatBytes(s.heapMin))})</span>`),
        row('Free PSRAM', `${esc(formatBytes(s.psramFree))}${s.psramMin != null ? ` <span class="muted">(lowest ${esc(formatBytes(s.psramMin))})</span>` : ''}`),
        row('Chip temperature', s.tempC == null ? 'unknown' : `${esc(s.tempC)} °C`),
        row('Wi-Fi', wifi),
        row('Clock', s.timeValid && this.clockBase != null
          ? `${esc(new Date(this.clockBase + performance.now()).toLocaleString())} <span class="muted">(the drive's clock, shown in this browser's time zone)</span>`
          : 'not set yet'),
        row('Time sync', s.timeValid ? (n.state === 'connected' ? 'from the internet' : "from a browser's clock") : 'waiting for the internet, or a browser on the setup network'),
      ].join('');
    };
    this.watch('sys', draw);
    this.watch('net', draw, { now: false });
  }
}
