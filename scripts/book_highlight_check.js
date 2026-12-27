// Checks book/ymm-highlight.js against the highlight.js bundle of the built site.
// usage: node scripts/book_highlight_check.js        (run from anywhere; needs docs/book/highlight-*.js)
const fs = require('fs'), path = require('path'), vm = require('vm');
const root = path.join(__dirname, '..');
const bundle = fs.readdirSync(path.join(root, 'docs/book')).find(f => /^highlight-.*\.js$/.test(f));
const ctx = { window: {}, document: { querySelectorAll: () => [] } };
ctx.self = ctx.window; vm.createContext(ctx);
vm.runInContext(fs.readFileSync(path.join(root, 'docs/book', bundle), 'utf8'), ctx);
ctx.window.hljs = ctx.hljs = ctx.window.hljs || ctx.hljs;
vm.runInContext(fs.readFileSync(path.join(root, 'book/ymm-highlight.js'), 'utf8'), ctx);
const hl = code => ctx.hljs.highlight('ymm', code, true).value;
// [code, text that must be wrapped in <span class="hljs-CLASS">, class]  (null class: must not be wrapped in that class)
const CASES = [
  ['let weak self.parent: Node | None = None', 'let weak', 'keyword'],
  ['let acyclic self.next: Node | None = None', 'let acyclic', 'keyword'],
  ['let const weak obj.shared: Node | None = None', 'weak', 'keyword'],
  ['f(%size = 3)', '%size', 'params'], ['f(a, %size = 3)', '%size', 'params'], ['"a,b".replace(%old = ",", %new = ";")', '%new', 'params'],
  ['f(a,\n   %depth = 2)', '%depth', 'params'],
  ['define type Num = int | float', 'define type', 'keyword'], ['define type Num = int | float', 'Num', 'title'],
  ['define type Table[V] = dict[str, list[V]]', 'Table', 'title'], ['import Number from Types', 'Types', 'built_in'],
  ['define function f[T: not int](x: T): {', 'not', 'keyword'],
  ['eprintln("x")', 'eprintln', 'built_in'], ['eprint("x")', 'eprint', 'built_in'],
];
const NOT = [
  ['let type = 1', 'type', 'keyword'], ['define function type(): {', 'type', 'keyword'], ['let Num = 2', 'Num', 'title'],
  ['let weak = 3', 'weak', 'keyword'], ['x = weak + acyclic', 'weak', 'keyword'], ['let acyclic = weak', 'acyclic', 'keyword'],
  ['let z = a % b', '% b', 'params'], ['let z = a %b', '%b', 'params'], ['let z = f(a, b %c)', '%c', 'params'], ['x %= 3', '%=', 'params'],
  ['let z = f(a %b == 1)', '%b', 'params'], ['print("%size = 3")', '%size', 'params'], ['let s = f"{a %b}"', '%b', 'params'],
];
let bad = 0;
const has = (html, text, cls) => new RegExp('<span class="hljs-' + cls + '">[^<]*' + text.replace(/[.*+?^${}()|[\]\\%]/g, '\\$&') + '[^<]*</span>').test(html);
for (const [code, text, cls] of CASES) if (!has(hl(code), text, cls)) { bad++; console.log('FAIL want', cls, 'on', JSON.stringify(text), 'in', JSON.stringify(code), '\n  ', hl(code)); }
for (const [code, text, cls] of NOT) if (has(hl(code), text, cls)) { bad++; console.log('FAIL', JSON.stringify(text), 'must not be', cls, 'in', JSON.stringify(code), '\n  ', hl(code)); }
console.log(bad ? bad + ' failed' : (CASES.length + NOT.length) + ' highlighter checks ok');
process.exit(bad ? 1 : 0);
