// Settings: the settings groups from the firmware's schema as tabs (the Workbench 2.0 Prefs look),
// each drawn by <ard-settings-form>, some with a panel of their own above the form
// (settings-panels.js: Wi-Fi, Network access, Sound, Drive, Time, Touch logo, Lights), plus
// Appearance: the theme this browser keeps for itself, and the drive's UI level. /settings/<group>
// opens a tab. Which tabs show follows the UI level (ui.level, docs/WEB_UI.md "UI levels"):
//   clean     Appearance (theme, UI level) and Sound (volume and mute only)
//   setup     every tab with a panel or a setting that isn't advanced; advanced settings hidden
//   advanced  every tab, with its advanced settings under their own heading
import Page from './page.js';
import { href, navigate } from '../core/router.js';
import { atLeast, level } from '../core/registry.js';
import { THEMES, apply as applyTheme, current as currentTheme } from '../core/theme.js';
import { loadSettings } from '../components/ard-settings-form.js';
import { esc, icon } from '../core/ui.js';
import { PANELS } from './settings-panels.js';

const APPEARANCE = { id: 'appearance', title: 'Appearance', tip: "How this page looks in this browser (other browsers keep their own), and how much the drive's admin page shows.", icon: 'appearance' };
// At the Clean level, Sound shows only these.
const CLEAN_SOUND = 'sound.volume,sound.mute';

const FONTS = [
  { value: 'classic', label: "The theme's font", tip: 'Topaz, the Amiga font, in the Workbench themes; DejaVu Sans in AmigaOS 4.1.' },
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

/** The tabs shown at the current UI level, in order. */
function visibleGroups(schema) {
  const groups = [...schema.groups].sort((a, b) => (a.order ?? 0) - (b.order ?? 0));
  if (!atLeast('setup')) return [APPEARANCE, ...groups.filter(g => g.id === 'sound')];
  const plain = new Set(schema.settings.filter(s => !s.advanced && s.key !== 'ui.level').map(s => s.group));
  const shown = atLeast('advanced') ? groups : groups.filter(g => PANELS[g.id] || plain.has(g.id));
  return [...shown, APPEARANCE];
}

export default class SettingsPage extends Page {
  levelAware = true;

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
    const groups = visibleGroups(schema);
    const want = params[0];
    const cur = groups.find(g => g.id === want) || groups[0];
    if (want !== cur.id) { navigate(`/settings/${cur.id}`, { replace: true }); return; }
    this.tabs.innerHTML = groups.map(g => `<a role="tab" href="${href('/settings/' + esc(g.id))}" id="tab-${esc(g.id)}" data-tip="${esc(g.tip)}"
        aria-selected="${g.id === cur.id}" tabindex="${g.id === cur.id ? 0 : -1}" aria-controls="panel-${esc(g.id)}">${icon(g.icon || 'prefs', 'icon small')}${esc(g.title)}</a>`).join('');
    for (const p of this.panels.children) p.hidden = true;
    // A tab's panel is drawn once per UI level: the level decides what it holds.
    const cacheKey = `${cur.id}:${level()}`;
    let panel = this.forms.get(cacheKey);
    if (!panel) {
      for (const [k, old] of this.forms) if (k.startsWith(`${cur.id}:`)) { old.remove(); this.forms.delete(k); }
      panel = document.createElement('div');
      panel.id = `panel-${cur.id}`;
      panel.setAttribute('role', 'tabpanel');
      panel.setAttribute('aria-labelledby', `tab-${cur.id}`);
      const clean = !atLeast('setup');
      const extra = clean ? null : PANELS[cur.id];
      if (cur.id === 'appearance') this.appearance(panel);
      else {
        const only = clean && cur.id === 'sound' ? CLEAN_SOUND : '';
        const skip = [extra?.skip, cur.id === 'ui' ? 'ui.level' : ''].filter(Boolean).join(',');
        panel.innerHTML = `<p class="muted">${esc(cur.tip)}</p><div class="panel-extra"></div>
          <ard-settings-form group="${esc(cur.id)}" skip="${esc(skip)}" only="${esc(only)}"></ard-settings-form>`;
      }
      this.panels.append(panel);
      if (extra) panel.handler = extra.build(panel.querySelector('.panel-extra'), panel.querySelector('ard-settings-form'));
      this.forms.set(cacheKey, panel);
    }
    panel.hidden = false;
    panel.handler?.show(this);
    this.setTitle(`Settings: ${cur.title}`);
  }

  appearance(panel) {
    const more = atLeast('setup');
    panel.innerHTML = `<p class="muted">${esc(APPEARANCE.tip)}</p>
      <ard-field label="Theme" tip="The look of this page in this browser: colours, font, windows, icons and desktop."><ard-cycle class="theme" data-tip-ok label="Theme"></ard-cycle></ard-field>
      ${more ? `<ard-field label="Font" tip="The theme's own font, or your system's font."><ard-cycle class="font" data-tip-ok label="Font"></ard-cycle></ard-field>
      <ard-field label="Help on touch screens" tip="Whether this page opens in help mode on a phone or tablet: a tap then shows what something does instead of doing it.">
        <ard-cycle class="help" data-tip-ok label="Help on touch screens"></ard-cycle></ard-field>` : ''}
      <ard-settings-form group="ui" only="ui.level"></ard-settings-form>`;
    const html = document.documentElement;
    const theme = panel.querySelector('.theme');
    theme.options = THEMES;
    theme.value = currentTheme();
    theme.addEventListener('change', () => applyTheme(theme.value));
    const font = panel.querySelector('.font');
    if (font) {
      font.options = FONTS;
      font.value = html.dataset.font || 'classic';
      font.addEventListener('change', () => { html.dataset.font = font.value; local('ard.font', font.value); });
    }
    const help = panel.querySelector('.help');
    if (help) {
      help.options = HELP;
      help.value = local('ard.helpStart') || 'off';
      help.addEventListener('change', () => local('ard.helpStart', help.value));
    }
  }
}
