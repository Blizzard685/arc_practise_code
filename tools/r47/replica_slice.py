"""忠实复刻 PracticeGenerator 的按物量切片，量三件事：
  1) pickByIndex 选出的 202 个物件，时间上是不是连续的一段；
  2) [t0,t1] 区间内有多少物件因为「下标不在范围内」被 cutBoundaries 直接丢掉；
  3) 产物开头到第一个「玩家看得见的键」隔了多久（=「没有键的开始」）。
"""
import zipfile, re, sys, json

STMT = re.compile(r'^(\s*)([A-Za-z_][A-Za-z0-9_]*)(\s*)\(')
BARE = re.compile(r'^(\s*)\(')
ARCTAP = re.compile(r'arctap\s*\(\s*(-?\d+)\s*\)')


def stmt_close(s, open_idx):
    depth = 0
    for i in range(open_idx, len(s)):
        if s[i] == '(':
            depth += 1
        elif s[i] == ')':
            depth -= 1
            if depth == 0:
                return i
    return -1


def split_args(s):
    out, depth, cur = [], 0, ''
    for c in s:
        if c in '([{':
            depth += 1
            cur += c
        elif c in ')]}':
            depth -= 1
            cur += c
        elif c == ',' and depth == 0:
            out.append(cur)
            cur = ''
        else:
            cur += c
    out.append(cur)
    return out


def build_inventory(text):
    """与 Java 的 buildInventory 同口径：文件顺序、含 noinput。"""
    lines = text.split('\n')
    notes, groups = [], []
    in_header = True
    for idx, raw in enumerate(lines):
        s = raw.strip()
        if in_header:
            if s == '-':
                in_header = False
            continue
        if not s or s.startswith('//'):
            continue
        if s.startswith('timinggroup'):
            groups.append('noinput' in s)
            continue
        if s in ('};', '}'):
            if groups:
                groups.pop()
            continue
        noinput = any(groups)
        m = STMT.match(s)
        if not m:
            if BARE.match(s):
                op = s.index('(')
                cl = stmt_close(s, op)
                if cl < 0:
                    continue
                try:
                    t = int(split_args(s[op + 1:cl])[0].strip())
                except Exception:
                    continue
                notes.append(dict(kind='tap', start=t, end=t, line=idx, noinput=noinput, arctaps=[]))
            continue
        name = m.group(2)
        cl = stmt_close(s, m.end() - 1)
        if cl < 0:
            continue
        if name in ('hold', 'arc'):
            args = split_args(s[m.end():cl])
            try:
                a, b = int(args[0].strip()), int(args[1].strip())
            except Exception:
                continue
            taps = [int(x) for x in ARCTAP.findall(s[cl + 1:])] if name == 'arc' else []
            notes.append(dict(kind=name, start=a, end=b, line=idx, noinput=noinput, arctaps=taps))
    return notes


def pick_by_index(notes, i0, i1):
    return notes[max(0, i0 - 1):min(i1, len(notes))]


def analyse(text, i0, i1):
    notes = build_inventory(text)
    picked = pick_by_index(notes, i0, i1)
    if not picked:
        return None
    t0 = min(n['start'] for n in picked)
    t1 = max(n['end'] for n in picked)
    keep_lines = {n['line'] for n in picked}
    # [t0,t1] 内被丢掉的物件（下标不在范围内）
    dropped = [n for n in notes
               if n['line'] not in keep_lines and n['start'] <= t1 and n['end'] >= t0]
    # 产物里玩家看得见的键（noinput 不显示）
    visible = [n for n in picked if not n['noinput']]
    first_visible = min(n['start'] for n in visible) - t0 if visible else None
    return dict(total=len(notes), picked=len(picked), t0=t0, t1=t1,
                dropped_in_range=len(dropped),
                dropped_visible=sum(1 for n in dropped if not n['noinput']),
                first_visible_ms=first_visible,
                noinput_picked=sum(1 for n in picked if n['noinput']),
                picked_times=sorted(n['start'] for n in picked))


def main():
    apk = sys.argv[1]
    want = sys.argv[2:] if len(sys.argv) > 2 else None
    z = zipfile.ZipFile(apk)
    names = [n for n in z.namelist() if re.match(r'assets/songs/[^/]+/\d+\.aff$', n)]
    rows = []
    for n in names:
        if want and not any(w in n for w in want):
            continue
        try:
            text = z.read(n).decode('utf-8', 'replace')
        except Exception:
            continue
        r = analyse(text, 132, 333)
        if not r:
            continue
        rows.append((n, r))
    rows.sort(key=lambda kv: -kv[1]['dropped_in_range'])
    print(f'共分析 {len(rows)} 张谱（按物量 132..333）\n')
    print(f'{"谱面":46s} {"物件":>6s} {"t0":>8s} {"t1":>8s} {"区间内被丢":>8s} '
          f'{"开头无键(ms)":>10s} {"选中noinput":>9s}')
    for n, r in rows[:20]:
        print(f'{n[13:]:46s} {r["total"]:6d} {r["t0"]:8d} {r["t1"]:8d} {r["dropped_in_range"]:8d} '
              f'{(r["first_visible_ms"] if r["first_visible_ms"] is not None else -1):10d} '
              f'{r["noinput_picked"]:9d}')
    bad = [x for x in rows if x[1]['dropped_in_range'] > 0]
    print(f'\n区间内发生「丢物件」的谱面：{len(bad)} / {len(rows)}')
    head = [x for x in rows if x[1]['first_visible_ms'] and x[1]['first_visible_ms'] > 0]
    print(f'开头「没有键」（>0 ms）的谱面：{len(head)} / {len(rows)}')
    json.dump([(n, {k: v for k, v in r.items() if k != 'picked_times'}) for n, r in rows],
              open('D:/vscode-Programs/ARC/.tmp/r47/slice132.json', 'w'), ensure_ascii=False)


main()
