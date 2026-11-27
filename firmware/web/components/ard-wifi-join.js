// <ard-wifi-join></ard-wifi-join>   (quiet: no result requester; the page shows the result)
// Joining a Wi-Fi network: Scan lists the networks the drive can hear (signal bars, a padlock for a
// password), choosing one (or "Other network…") asks for its password, and Join saves it and waits
// for the outcome (up to 30 s). Fires 'joined' with detail {ok, ip, host, error, pending, ssid,
// fromSetup}: fromSetup is true when this browser is on the drive's setup network, which turns
// off 60 s after a successful join.
import { get, post } from '../core/api.js';
import { esc, icon, requester } from '../core/ui.js';

const bars = rssi => (rssi > -55 ? 4 : rssi > -67 ? 3 : rssi > -75 ? 2 : 1);
const onSetupNet = ip => /^1\.2\.3\.\d+$/.test(ip || '');

class ArdWifiJoin extends HTMLElement {
  connectedCallback() {
    if (this._ready) return;
    this._ready = true;
    this.innerHTML = `
      <div class="btn-row">
        <ard-button class="scan" icon="wifi" tip="Look for Wi-Fi networks the drive can hear. Takes a few seconds.">Scan</ard-button>
        <ard-button class="other" tip="Type the name of a network that isn't in the list (a hidden network).">Other network…</ard-button>
      </div>
      <p class="scan-status muted" role="status"></p>
      <div class="nets" role="list"></div>
      <form class="join" hidden>
        <ard-field label="Network" tip="The Wi-Fi network the drive will join.">
          <input class="ssid" data-tip-ok maxlength="32" autocomplete="off" autocapitalize="off" spellcheck="false" required>
        </ard-field>
        <ard-field label="Password" tip="The network's Wi-Fi password. Leave it empty for an open network. The drive never shows it again.">
          <input class="pass" type="password" data-tip-ok maxlength="63" autocomplete="off">
        </ard-field>
        <div class="btn-row">
          <ard-button type="submit" class="go" tip="Save this network and join it. The drive keeps its setup network on until it has joined.">Join</ard-button>
        </div>
        <p class="join-error" role="alert" hidden></p>
      </form>`;
    const $ = s => this.querySelector(s);
    $('.scan').addEventListener('click', () => this.scan());
    $('.other').addEventListener('click', () => this.choose('', true));
    $('.nets').addEventListener('click', e => {
      const b = e.target.closest('button[data-ssid]');
      if (b) this.choose(b.dataset.ssid, b.dataset.secure === '1');
    });
    $('.join').addEventListener('submit', e => { e.preventDefault(); this.join(); });
  }

  async scan() {
    const $ = s => this.querySelector(s);
    const b = $('.scan'), st = $('.scan-status');
    b.busy = true;
    st.textContent = 'Looking for networks…';
    try {
      const r = await get('/api/wifi/scan', { timeout: 15000 });
      const nets = r.networks || [];
      st.textContent = nets.length ? 'Choose your network:' : 'No networks found. Move the drive nearer the router and scan again.';
      $('.nets').innerHTML = nets.map(n => `<button type="button" class="net" role="listitem" data-ssid="${esc(n.ssid)}" data-secure="${n.secure ? 1 : 0}"
          data-tip="Join ${esc(n.ssid)} (signal ${n.rssi} dBm, channel ${n.channel}${n.secure ? ', needs a password' : ', open'}).">
          <span class="bars" data-n="${bars(n.rssi)}" aria-hidden="true"><i></i><i></i><i></i><i></i></span>
          <span class="net-name">${esc(n.ssid)}</span>${n.secure ? icon('lock', 'icon small') : '<span class="muted">open</span>'}</button>`).join('');
    } catch (e) {
      st.textContent = e.message;
    } finally {
      b.busy = false;
    }
  }

  choose(ssid, secure) {
    const f = this.querySelector('.join');
    f.hidden = false;
    const s = f.querySelector('.ssid'), p = f.querySelector('.pass');
    s.value = ssid;
    p.value = '';
    f.querySelector('.join-error').hidden = true;
    (ssid ? (secure ? p : f.querySelector('.go button')) : s).focus();
  }

  async join() {
    const f = this.querySelector('.join');
    const ssid = f.querySelector('.ssid').value.trim(), pass = f.querySelector('.pass').value;
    const err = f.querySelector('.join-error');
    err.hidden = true;
    if (pass && pass.length < 8) { err.textContent = 'A Wi-Fi password has at least 8 characters.'; err.hidden = false; return; }
    const go = f.querySelector('.go');
    go.busy = true;
    let callerIp = '';
    try { callerIp = (await get('/api/net')).callerIp; } catch { /* still try */ }
    let r;
    try {
      r = await post('/api/wifi/join', { ssid, pass }, { timeout: 40000 });
    } catch (e) {
      // On the setup network the answer can be lost while the drive's radio changes channel.
      r = { ok: false, pending: e.code === 'timeout' || e.code === 'offline', error: e.message };
    } finally {
      go.busy = false;
    }
    r.ssid = ssid;
    r.fromSetup = onSetupNet(callerIp);
    if (r.ok) f.querySelector('.pass').value = '';
    else if (!r.pending) { err.textContent = `Couldn't join ${ssid}: ${r.error || 'unknown error'}.`; err.hidden = false; }
    this.dispatchEvent(new CustomEvent('joined', { detail: r, bubbles: true }));
    if (!this.hasAttribute('quiet')) await showJoinResult(r);
  }
}

/** The requester after a join: where to find the drive now. */
export async function showJoinResult(r) {
  if (r.ok) {
    const url = `http://${r.ip}/`;
    const html = `<p>Connected! The drive is now at <strong>http://${esc(r.host || 'amigadrive.local')}</strong> (${esc(r.ip)}).</p>
      ${r.fromSetup ? '<p>This setup network turns off in 60 seconds — join your own Wi-Fi on this device and open that address now.</p>' : ''}`;
    const open = await requester({ title: 'Wi-Fi', html, ok: 'Open it', okTip: `Open the drive's page at ${url}.`,
                                   cancel: 'Stay here', cancelTip: 'Close this and stay on this page.' });
    if (open) location.href = url;
  } else if (r.pending) {
    await requester({ title: 'Wi-Fi', cancel: null, ok: 'OK', okTip: 'Close this.',
      text: `The drive is still trying to join ${r.ssid}. If it joins, the setup network goes off a minute later; otherwise it stays on and you can try again.` });
  }
}

customElements.get('ard-wifi-join') || customElements.define('ard-wifi-join', ArdWifiJoin);
