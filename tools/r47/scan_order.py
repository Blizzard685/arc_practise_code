import zipfile, re, json, sys, collections

APK = sys.argv[1]
STMT = re.compile(r'^([A-Za-z_][A-Za-z0-9_]*)\s*\(')
ARCTAP = re.compile(r'arctap\s*\(\s*(-?\d+)\s*\)')

def parse(text):
    lines = text.split('\n')
    hdr = True
    stack = []
    objs = []   # (start, end, kind, lineidx, noinput)
    groups = 0
    noinput_groups = 0
    for i, raw in enumerate(lines):
        s = raw.strip()
        if hdr:
            if s == '-': hdr = False
            continue
        if not s or s.startswith('//'): continue
        if s.startswith('timinggroup'):
            ni = 'noinput' in s
            stack.append(ni)
            groups += 1
            if ni: noinput_groups += 1
            continue
        if s in ('};', '}'):
            if stack: stack.pop()
            continue
        ni = any(stack)
        m = STMT.match(s)
        name = m.group(1) if m else ''
        if name in ('hold', 'arc'):
            inner = s[m.end()-1:]
            depth = 0; close = -1
            for k, c in enumerate(inner):
                if c == '(': depth += 1
                elif c == ')':
                    depth -= 1
                    if depth == 0: close = k; break
            args = inner[1:close].split(',')
            try:
                a = int(args[0].strip()); b = int(args[1].strip())
            except Exception:
                continue
            ats = [int(x) for x in ARCTAP.findall(s[close+1:])]
            objs.append((a, b, name, i, ni, len(ats)))
        elif not m and s.startswith('('):
            close = s.find(')')
            try:
                a = int(s[1:close].split(',')[0].strip())
            except Exception:
                continue
            objs.append((a, a, 'tap', i, ni, 0))
    return objs, groups, noinput_groups

z = zipfile.ZipFile(APK)
names = [n for n in z.namelist() if re.match(r'assets/songs/[^/]+/\d+\.aff$', n)]
print(f"charts found: {len(names)}")

bad = []
stats = collections.Counter()
for n in names:
    try:
        text = z.read(n).decode('utf-8')
    except Exception as e:
        continue
    objs, groups, nigroups = parse(text)
    if not objs: continue
    stats['charts'] += 1
    if groups: stats['with_groups'] += 1
    if nigroups: stats['with_noinput'] += 1
    ing = sum(1 for o in objs if o[4])
    if ing: stats['with_noinput_objects'] += 1
    # file order vs time order (by start)
    starts = [o[0] for o in objs]
    inv = sum(1 for k in range(1, len(starts)) if starts[k] < starts[k-1])
    if inv:
        stats['inversions'] += 1
        # displacement: index in file order vs index in time order
        order = sorted(range(len(objs)), key=lambda k: (objs[k][0], k))
        pos = [0]*len(objs)
        for rank, k in enumerate(order): pos[k] = rank
        disp = [pos[k] - k for k in range(len(objs))]
        mx = max(abs(d) for d in disp)
        bad.append((n, len(objs), groups, nigroups, inv, mx))

print(json.dumps(dict(stats), ensure_ascii=False, indent=1))
print(f"\ncharts with file-order != time-order: {len(bad)}")
for row in sorted(bad, key=lambda r: -r[5])[:25]:
    print(f"  {row[0]:55s} objs={row[1]:5d} groups={row[2]:2d} noinput={row[3]:2d} inv={row[4]:4d} maxDisp={row[5]}")
json.dump(bad, open('D:/vscode-Programs/ARC/.tmp/r47/order_bad.json','w'))
