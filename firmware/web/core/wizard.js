// wizard.js - first-time setup, for a drive that isn't on Wi-Fi yet: welcome, join your Wi-Fi,
// (where to keep disks, once the drive has an SD card), done. Offered by itself when this browser
// is on the drive's setup network (1.2.3.x), no Wi-Fi network is saved and ui.wizardDone is off;
// About > "Run setup again" opens it any time. "Skip setup" is always there. Finishing or skipping
// sets ui.wizardDone, so it isn't offered again.
import '../components/ard-wifi-join.js';
import { get, patch } from './api.js';
import { hasCapability } from './registry.js';
import { esc, toast } from './ui.js';

let open = false;

async function markDone() {
  try { await patch('/api/settings', { 'ui.wizardDone': true }); } catch { /* the drive may be changing network */ }
}

/** Opens the wizard if this drive and browser need it. */
export async function offerWizard() {
  try {
    const net = await get('/api/net');
    if (!/^1\.2\.3\.\d+$/.test(net.callerIp || '')) return;
    const s = await get('/api/settings');
    const v = k => s.settings.find(x => x.key === k)?.value;
    if (v('wifi.ssid') || v('ui.wizardDone')) return;
  } catch { return; }
  showWizard();
}

/** Opens the wizard. */
export function showWizard() {
  if (open) return;
  open = true;
  const d = document.createElement('dialog');
  d.className = 'requester wizard';
  d.setAttribute('aria-labelledby', 'wiz-title');
  d.innerHTML = `<div class="req-title" id="wiz-title">Set up your drive</div>
    <div class="req-body"></div>
    <div class="req-buttons">
      <ard-button class="next" tip="Go to the next step.">Next</ard-button>
      <ard-button class="skip" tip="Close setup. You can run it again from the About page.">Skip setup</ard-button>
    </div>`;
  const body = d.querySelector('.req-body'), next = d.querySelector('.next'), skip = d.querySelector('.skip');
  const shell = document.getElementById('shell');
  let joined = null;
  const steps = ['welcome', 'wifi', ...(hasCapability('sd') ? ['storage'] : []), 'done'];
  let i = 0;

  const draw = () => {
    const step = steps[i];
    next.hidden = false;
    skip.hidden = step === 'done';
    if (step === 'welcome') {
      body.innerHTML = `<p>This is your Retro Amiga Drive. It holds your Amiga disk images and gives them to WinUAE or Amiberry over USB, just like a real floppy drive.</p>
        <p>Let's connect it to your Wi-Fi, so you can open this page from any computer or phone at home.</p>`;
      next.label = 'Next';
    } else if (step === 'wifi') {
      body.innerHTML = `<p>Choose your home Wi-Fi network and type its password.</p><ard-wifi-join quiet></ard-wifi-join>
        <p class="wiz-msg" role="status"></p>`;
      next.label = 'Skip this step';
      next.setAttribute('tip', 'Leave the drive on its own setup network for now. You can join Wi-Fi later in Settings.');
      body.querySelector('ard-wifi-join').addEventListener('joined', e => {
        const r = e.detail;
        if (r.ok) { joined = r; markDone(); i++; draw(); return; }
        if (r.pending) body.querySelector('.wiz-msg').textContent = `The drive is still trying to join ${r.ssid}. Wait a moment, then check Settings > Wi-Fi.`;
      });
      body.querySelector('.scan button')?.click();  // start with the list
    } else if (step === 'storage') {
      body.innerHTML = `<p>Your drive has an SD card. Choose where new disks go on the Storage page.</p>`;
      next.label = 'Next';
      next.setAttribute('tip', 'Go to the next step.');
    } else {
      const sd = hasCapability('sd') ? '' : '<p>You can add an SD card later, for many more disks.</p>';
      body.innerHTML = joined
        ? `<p>Done! The drive is on <strong>${esc(joined.ssid)}</strong> at <strong>http://${esc(joined.host || 'amigadrive.local')}</strong> (${esc(joined.ip)}).</p>
           ${joined.fromSetup ? '<p>This setup network turns off in a minute: join your own Wi-Fi on this device, then open that address.</p>' : ''}`
        : '<p>Done. The drive stays on its own setup network; join your Wi-Fi any time in Settings &gt; Wi-Fi.</p>';
      body.insertAdjacentHTML('beforeend', `${sd}<p>Tip: the button on the drive changes disks. Press it for the next disk of a collection; hold it for 1.5 seconds to eject.</p>`);
      next.label = joined ? 'Open it' : 'Finish';
      next.setAttribute('tip', joined ? `Open the drive's page at http://${joined.ip}/.` : 'Close setup.');
    }
  };

  next.addEventListener('click', () => {
    const step = steps[i];
    if (step === 'done') {
      markDone();
      d.close();
      if (joined) location.href = `http://${joined.ip}/`;
      return;
    }
    i++;
    draw();
  });
  skip.addEventListener('click', () => { markDone(); d.close(); toast('Setup skipped. About > Run setup again opens it.'); });
  d.addEventListener('cancel', e => e.preventDefault());  // Escape doesn't lose a half-done join
  d.addEventListener('close', () => {
    open = false;
    if (shell && !document.querySelector('dialog[open]')) shell.inert = false;
    setTimeout(() => d.remove(), 200);
  });
  document.body.append(d);
  if (shell) shell.inert = true;
  d.showModal();
  draw();
}
