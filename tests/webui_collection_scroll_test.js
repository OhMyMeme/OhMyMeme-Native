const fs = require('fs');
const path = require('path');
const vm = require('vm');

const html = fs.readFileSync(
  path.join(__dirname, '..', 'resources', 'webui', 'index.html'),
  'utf8',
);

const required = [
  "const memePageSize = 100",
  "loadMoreMemes()",
  "memePageOffset",
  "memePageHasMore",
  "collectionBar.addEventListener('pointerdown'",
  "collectionBar.addEventListener('pointermove'",
  "collectionBar.addEventListener('wheel'",
  'is-dragging',
  "img.loading = 'lazy'",
  "img.decoding = 'async'",
];

for (const marker of required) {
  if (!html.includes(marker)) {
    throw new Error(`missing WebUI collection marker: ${marker}`);
  }
}

if (!/api\('search_memes',[\s\S]*memePageOffset,[\s\S]*memePageSize/.test(html)) {
  throw new Error('search_memes is not called with pagination arguments');
}

const dragStart = html.indexOf('let collectionBarDrag = null;');
const dragEnd = html.indexOf('function toggleCollection', dragStart);
if (dragStart < 0 || dragEnd < 0) {
  throw new Error('collection bar drag implementation is missing');
}

const listeners = new Map();
const captured = new Set();
const collectionBar = {
  scrollLeft: 0,
  classList: { add() {}, remove() {} },
  addEventListener(type, handler) { listeners.set(type, handler); },
  setPointerCapture(pointerId) { captured.add(pointerId); },
  releasePointerCapture(pointerId) { captured.delete(pointerId); },
  hasPointerCapture(pointerId) { return captured.has(pointerId); },
};
const context = {
  document: { getElementById: id => id === 'colbar' ? collectionBar : null },
  setTimeout,
};
vm.createContext(context);
vm.runInContext(html.slice(dragStart, dragEnd), context);

let selected = 0;
const tag = { onclick: () => { selected++; } };
listeners.get('pointerdown')({ button: 0, pointerId: 1, clientX: 100 });
if (captured.has(1)) {
  throw new Error('a simple collection click captures the pointer');
}
listeners.get('pointerup')({ pointerId: 1 });
const click = {
  preventDefault() { this.prevented = true; },
  stopPropagation() { this.stopped = true; },
};
listeners.get('click')(click);
if (!click.stopped) tag.onclick();
if (selected !== 1) {
  throw new Error('a simple collection click is suppressed');
}

listeners.get('pointerdown')({ button: 0, pointerId: 2, clientX: 100 });
listeners.get('pointermove')({ pointerId: 2, clientX: 110 });
if (!captured.has(2)) {
  throw new Error('a real collection-bar drag does not capture the pointer');
}
listeners.get('pointerup')({ pointerId: 2 });
const draggedClick = {
  preventDefault() { this.prevented = true; },
  stopPropagation() { this.stopped = true; },
};
listeners.get('click')(draggedClick);
if (!draggedClick.stopped) tag.onclick();
if (selected !== 1) {
  throw new Error('a collection-bar drag incorrectly switches collection');
}

console.log('WEBUI_COLLECTION_SCROLL=PASS');
