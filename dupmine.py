import importlib.util
from pathlib import Path
spec = importlib.util.spec_from_file_location("dupcheck", "tools/ci/dupcheck.py")
m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
root = Path('.').resolve()
rules = m.load_rules(root)
cfg = rules.get('dup', {})
files = m.collect_sources(root, rules)
tb = {}
for p in files:
    rel = str(p.relative_to(root)).replace(chr(92), '/')
    tb[rel] = m.read_tokens(p)
minf = cfg.get('min_tokens_per_file', 120)
tb = {k: v for k, v in tb.items() if len(v) >= minf}
rep = m.analyse(tb, cfg.get('window_tokens', 40), 10000)
mine = [x for x in rep.matches if 'SessionPath' in x.file_a + x.file_b or 'LinkTuning' in x.file_a + x.file_b]
print('total matches', len(rep.matches), 'mine', len(mine), 'dup_tokens', rep.dup_tokens)
for x in mine:
    print('%4d  %s:%d <-> %s:%d' % (x.tokens, x.file_a, x.line_a, x.file_b, x.line_b))
