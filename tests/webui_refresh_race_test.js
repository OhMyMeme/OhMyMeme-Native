const fs = require('fs');
const path = require('path');
const vm = require('vm');

const inputPath = process.argv[2]
  ? path.resolve(process.argv[2])
  : path.resolve(__dirname, '..', 'resources', 'webui', 'index.html');
if (!fs.existsSync(inputPath)) {
  console.error(`WebUI source file not found: ${inputPath}`);
  console.error('Usage: node tests/webui_refresh_race_test.js [path-to-index.html]');
  process.exit(1);
}
const source = fs.readFileSync(inputPath, 'utf8');

function extractFunction(name) {
  const marker = `async function ${name}(`;
  const start = source.indexOf(marker);
  if (start < 0) throw new Error(`missing ${name}`);
  const brace = source.indexOf('{', start);
  let depth = 0;
  for (let index = brace; index < source.length; index++) {
    if (source[index] === '{') depth++;
    if (source[index] === '}' && --depth === 0) {
      return source.slice(start, index + 1);
    }
  }
  throw new Error(`unterminated ${name}`);
}

const pending = [];
const context = {
  document: { getElementById: () => ({ value: '' }) },
  renderGrid: () => {},
  pywebview: {
    api: {
      search_memes: () => new Promise(resolve => pending.push(resolve)),
    },
  },
  console,
};
vm.createContext(context);
vm.runInContext(`
  let memes = [], activeTags = new Set(), activeCollection = -1;
  let memeRefreshSequence = 0;
  const memePageSize = 100;
  let memePageOffset = 0;
  let memePageHasMore = true;
  let memePageLoading = false;
  ${extractFunction('api')}
  ${extractFunction('refreshMemes')}
  globalThis.refreshMemesForTest = refreshMemes;
  globalThis.memesForTest = () => memes;
`, context);

(async () => {
  const oldEmptyRefresh = context.refreshMemesForTest();
  const committedImportRefresh = context.refreshMemesForTest();
  pending[1]([{ id: 1, name: 'imported' }]);
  await committedImportRefresh;
  pending[0]([]);
  await oldEmptyRefresh;
  if (context.memesForTest().length !== 1) {
    throw new Error('stale empty refresh replaced the committed import result');
  }
  console.log('WEBUI_REFRESH_RACE=PASS');
})().catch(error => {
  console.error(error.message);
  process.exitCode = 1;
});
