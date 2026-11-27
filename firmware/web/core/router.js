// router.js - path routing (/settings, /settings/wifi, /library/d42): the Navigation API where
// the browser has it, else history.pushState and popstate. Page changes run inside a View
// Transition unless the user prefers reduced motion. The drive serves index.html for every
// path that isn't a file, so a reload on /settings/wifi works.
import { dev } from './api.js';

let onRoute = () => {};
const reduced = matchMedia('(prefers-reduced-motion: reduce)');

/** A link to an app path, keeping the developer parameters (?ws=, ?mock=). */
export const href = path => path + dev.query;

function render(url) {
  const run = () => onRoute(url);
  if (document.startViewTransition && !reduced.matches) {
    const t = document.startViewTransition(run);
    return t.updateCallbackDone;
  }
  return run();
}

const isAppUrl = url => url.origin === location.origin && !url.pathname.startsWith('/api') &&
  !/\.[a-z0-9]+$/i.test(url.pathname);

/** Goes to an app path, e.g. navigate('/settings/wifi'). */
export function navigate(path, { replace = false } = {}) {
  const target = new URL(href(path), location.origin);
  if (window.navigation?.navigate) {
    window.navigation.navigate(target.href, { history: replace ? 'replace' : 'auto' });
    return;
  }
  if (target.href !== location.href) history[replace ? 'replaceState' : 'pushState'](null, '', target.href);
  render(target);
}

/** Starts routing: fn(url) is called for the current URL and on every navigation. */
export function start(fn) {
  onRoute = fn;
  if (window.navigation && 'intercept' in (window.NavigateEvent?.prototype || {})) {
    navigation.addEventListener('navigate', e => {
      // A reload must really reload (new firmware brings a new page), so let it through.
      if (!e.canIntercept || e.hashChange || e.downloadRequest || e.formData || e.navigationType === 'reload') return;
      const url = new URL(e.destination.url);
      if (!isAppUrl(url)) return;
      e.intercept({ handler: () => render(url) });
    });
  } else {
    document.addEventListener('click', e => {
      if (e.defaultPrevented || e.button !== 0 || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
      const a = e.target.closest('a[href]');
      if (!a || a.target || a.hasAttribute('download')) return;
      const url = new URL(a.href, location.href);
      if (!isAppUrl(url)) return;
      e.preventDefault();
      if (url.href !== location.href) history.pushState(null, '', url.href);
      render(url);
    });
    addEventListener('popstate', () => render(new URL(location.href)));
  }
  return render(new URL(location.href));
}
