#include "ohmymeme/bridge_script.h"

namespace ohmymeme {

std::string_view bridge_bootstrap_script() {
    return R"JS((() => {
  const pending = new Map();
  let nextId = 1;

  const api = new Proxy({}, {
    get(_target, method) {
      return (...args) => new Promise((resolve, reject) => {
        const id = nextId++;
        pending.set(id, { resolve, reject });
        window.chrome.webview.postMessage(JSON.stringify({ id, method, args }));
      });
    }
  });

  window.chrome.webview.addEventListener('message', event => {
    try {
      const response = typeof event.data === 'string'
        ? JSON.parse(event.data)
        : event.data;
      const request = pending.get(response.id);
      if (!request) return;
      pending.delete(response.id);
      if (response.ok) {
        request.resolve(response.result);
      } else {
        const error = new Error(response.error?.message || 'Native API failed');
        error.code = response.error?.code || 'native_error';
        request.reject(error);
      }
    } catch (_error) {
      // Ignore messages that do not belong to the Native API bridge.
    }
  });

  window.pywebview = { api };
  window.dispatchEvent(new Event('pywebviewready'));
})();)JS";
}

}  // namespace ohmymeme
