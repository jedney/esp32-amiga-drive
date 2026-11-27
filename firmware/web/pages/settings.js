// Settings: every settings group from the firmware's schema as a tab (the Workbench 2.0 Prefs
// look), each drawn by <ard-settings-form>, some with a panel of their own above the form
// (settings-panels.js: Wi-Fi, Network access, Sound, Drive, Time), plus Appearance, which this
// browser keeps for itself. /settings/<group> opens a tab.
import Page from './page.js';
import { href, navigate } from '../core/router.js';
import { loadSettings } from '../components/ard-settings-form.js';
import { esc, icon } from '../core/ui.js';
import { PANELS } from './settings-panels.js';

const APPEARANCE = { id: 'appearance', title: 'Appearance', tip: 'How this page looks in this browser: colours and font. Other browsers keep their own.', icon: 'appearance' };

const THEMES = [
  { value: 'wb13', label: 'Workbench 1.3', tip: 'Blue and orange, as the Amiga 500.' },
  { value: 'wb31', label: 'Workbench 3.1', tip: 'Grey and blue, as the Amiga 1200.' },
  { value: 'contrast', label: 'High contrast', tip: 'White and yellow on black, easiest to read.' },
];
const FONTS = [
  { value: 'classic', label: 'Classic (Topaz)', tip: 'The Amiga font.' },
  { value: 'plain', label: 'Plain', tip: "Your system's own font, for easier reading." },
];

const HELP = [
  { value: 'off', label: 'Long press for help', tip: 'Taps act at once; hold a finger on something to see what it does.' },
  { value: 'touch', label: 'Start in help mode', tip: 'The page opens in help mode on touch screens; press ? to leave it.' },
];

const local = (k, v) => {
  try {
    if (v === undefined) return localStorage.getItem(k);
    localStorage.setItem(k, v);
  } catch { /* private mode: the choice lasts until the page is closed */ }
  return null;
};

export default class SettingsPage extends Page {
  render(root) {
    root.innerHTML = `<div class="tabs" role="tablist" aria-label="Settings groups"></div><div class="tab-panels"></div>`;
    this.tabs = root.querySelector('.tabs');
    this.panels = root.querySelector('.tab-panels');
    this.forms = new Map();
    this.tabs.addEventListener('keydown', e => {
      const d = { ArrowRight: 1, ArrowLeft: -1 }[e.key];
      if (!d) return;
      const t = [...this.tabs.querySelectorAll('[role=tab]')];
      const i = t.indexOf(document.activeElement);
      if (i < 0) return;
      e.preventDefault();
      t[(i + d + t.length) % t.length].focus();
    });
  }

  async onShow(params) {
    let schema;
    try {
      schema = await loadSettings();
    } catch (e) {
      this.panels.innerHTML = `<p>${esc(e.message)}</p>`;
      return;
    }
    const groups = [...schema.groups].sort((a, b) => (a.order ?? 0) - (b.order ?? 0));
    groups.push(APPEARANCE);
    const want = params[0];
    const cur = groups.find(g => g.id === want) || groups[0];
    if (want !== cur.id) { navigate(`/settings/${cur.id}`, { replace: true }); return; }
    this.tabs.innerHTML = groups.map(g => `<a role="tab" href="${href('/settings/' + esc(g.id))}" id="tab-${esc(g.id)}" data-tip="${esc(g.tip)}"
        aria-selected="${g.id === cur.id}" tabindex="${g.id === cur.id ? 0 : -1}" aria-controls="panel-${esc(g.id)}">${icon(g.icon || 'prefs', 'icon small')}${esc(g.title)}</a>`).join('');
    for (const p of this.panels.children) p.hidden = true;
    let panel = this.forms.get(cur.id);
    if (!panel) {
      panel = document.createElement('div');
      panel.id = `panel-${cur.id}`;
      panel.setAttribute('role', 'tabpanel');
      panel.setAttribute('aria-labelledby', `tab-${cur.id}`);
      const extra = PANELS[cur.id];
      if (cur.id === 'appearance') this.appearance(panel);
      else panel.innerHTML = `<p class="muted">${esc(cur.tip)}</p><div class="panel-extra"></div>
        <ard-settings-form group="${esc(cur.id)}" skip="${esc(extra?.skip || '')}"></ard-settings-form>`;
      this.panels.append(panel);
      if (extra) panel.handler = extra.build(panel.querySelector('.panel-extra'), panel.querySelector('ard-settings-form'));
      this.forms.set(cur.id, panel);
    }
    panel.hidden = false;
    panel.handler?.show(this);
    this.setTitle(`Settings: ${cur.title}`);
  }

  appearance(panel) {
    panel.innerHTML = `<p class="muted">${esc(APPEARANCE.tip)}</p>
      <ard-field label="Colours" tip="The colour scheme of this page."><ard-cycle class="theme" data-tip-ok label="Colours"></ard-cycle></ard-field>
      <ard-field label="Font" tip="The Amiga's Topaz font, or your system's own font."><ard-cycle class="font" data-tip-ok label="Font"></ard-cycle></ard-field>
      <ard-field label="Help on touch screens" tip="Whether this page opens in help mode on a phone or tablet: a tap then shows what something does instead of doing it.">
        <ard-cycle class="help" data-tip-ok label="Help on touch screens"></ard-cycle></ard-field>`;
    const html = document.documentElement;
    const theme = panel.querySelector('.theme'), font = panel.querySelector('.font');
    theme.options = THEMES;
    theme.value = html.dataset.theme || 'wb13';
    font.options = FONTS;
    font.value = html.dataset.font || 'classic';
    theme.addEventListener('change', () => { html.dataset.theme = theme.value; local('ard.theme', theme.value); });
    font.addEventListener('change', () => { html.dataset.font = font.value; local('ard.font', font.value); });
    const help = panel.querySelector('.help');
    help.options = HELP;
    help.value = local('ard.helpStart') || 'off';
    help.addEventListener('change', () => local('ard.helpStart', help.value));
  }
}
