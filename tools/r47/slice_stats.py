"""按物量切片的统计：区分「边界长条被丢（无害）」与「选中的物件在时间上根本不连续（致命）」。"""
import zipfile, re, json, io, sys
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding='utf-8')
exec(io.open('replica_slice.py', encoding='utf-8').read().split('def main()')[0])

APK = 'D:/arc-work/ui/practice_signed.apk'
z = zipfile.ZipFile(APK)
names = [n for n in z.namelist() if re.match(r'assets/songs/[^/]+/\d+\.aff$', n)]

rows = []
for n in names:
    try:
        text = z.read(n).decode('utf-8', 'replace')
    except Exception:
        continue
    notes = build_inventory(text)
    p = pick_by_index(notes, 132, 333)
    if len(p) < 2:
        continue
    t0 = min(x['start'] for x in p)
    t1 = max(x['end'] for x in p)
    keep = {x['line'] for x in p}
    dropped = [x for x in notes if x['line'] not in keep and x['start'] <= t1 and x['end'] >= t0]
    # 选中的物件按 start 排序后，相邻两个之间最大的空档
    ss = sorted(x['start'] for x in p)
    maxgap = max(ss[i + 1] - ss[i] for i in range(len(ss) - 1))
    # 中位间隔，用来判断 maxgap 是不是「离群」
    gaps = sorted(ss[i + 1] - ss[i] for i in range(len(ss) - 1))
    med = gaps[len(gaps) // 2]
    rows.append(dict(name=n[13:], total=len(notes), t0=t0, t1=t1, span=t1 - t0,
                     dropped=len(dropped), maxgap=maxgap, med=med,
                     outlier=maxgap > max(2000, 20 * max(med, 1))))

rows.sort(key=lambda r: -r['dropped'])
print(f'谱面总数 {len(rows)}')
print(f'区间内有物件被丢：{sum(1 for r in rows if r["dropped"] > 0)}')
print(f'  其中丢弃数 > 5：{sum(1 for r in rows if r["dropped"] > 5)}')
print(f'  其中丢弃数 > 50：{sum(1 for r in rows if r["dropped"] > 50)}')
print(f'选中物件时间不连续（存在离群空档）：{sum(1 for r in rows if r["outlier"])}')
print()
print(f'{"谱面":40s} {"物件":>6s} {"t0":>7s} {"t1":>8s} {"跨度(s)":>8s} {"丢弃":>6s} '
      f'{"最大空档":>8s} {"中位间隔":>7s}')
for r in rows[:18]:
    print(f'{r["name"]:40s} {r["total"]:6d} {r["t0"]:7d} {r["t1"]:8d} {r["span"]/1000:8.1f} '
          f'{r["dropped"]:6d} {r["maxgap"]:8d} {r["med"]:7d}')
print()
print('---- 丢弃数 1~5 的（边界长条，无害？）抽样 ----')
small = [r for r in rows if 1 <= r['dropped'] <= 5]
print(f'共 {len(small)} 张，其中时间不连续的 {sum(1 for r in small if r["outlier"])} 张')
for r in small[:8]:
    print(f'{r["name"]:40s} t0={r["t0"]:7d} t1={r["t1"]:8d} 丢弃={r["dropped"]} '
          f'最大空档={r["maxgap"]} 中位={r["med"]}')
json.dump(rows, open('D:/vscode-Programs/ARC/.tmp/r47/slice_stats.json', 'w'), ensure_ascii=False)
