#!/usr/bin/env bash
# 无线推包（可断点续推）：等设备 -> 推 256 MiB 分片 -> 机上拼包 -> 机上核哈希
#                       -> 拷进 /sdcard/Download -> 清 /data/local/tmp
#
# 用法：
#   bash tools/r47/push_apk.sh <本地 apk> <机上文件名> [期望 sha256]
# 例：
#   bash tools/r47/push_apk.sh D:/arc-work/ui/practice_signed.apk arc_r47_d8e9e9a5.apk d8e9e9a5...
#
# 为什么要有这个脚本（2026-12-09，两条都是实测踩出来的）：
#   1. Git Bash 会把远端路径 /data/local/tmp/... 改写成 C:/Program Files/Git/data/...，
#      adb push 照样打一行 "1 file pushed, 0 skipped" 的统计，但机上什么都没有。
#      ⇒ 必须 MSYS_NO_PATHCONV=1，并且每片推完在机上核字节数（那行统计不是交付凭据）。
#   2. `adb devices` 的分隔符是 **TAB**，而序列号本身可能含空格
#      （实测 `adb-ARRSVB4522037649-RFflhE (2)._adb-tls-connect._tcp`）。
#      按任意空白切会把序列号截断成不存在的东西 ⇒ 每条命令都是 device not found。
#      ⇒ 必须 `awk -F'\t'`，并且用之前拿 `echo ok` 探一下能不能真 shell。
#   3. 无线调试会中途掉线、mDNS 名字会变、还可能同时挂两条记录
#      ⇒ 每次用设备前重新解析，不缓存序列号。
#   4. 3.7 GB 单文件走无线必断 ⇒ 256 MiB 分片 + 机上 cat。
#
# 不装机：只把包放进 /sdcard/Download，文件名带构建身份，交给需求方自己点。

set -u
export MSYS_NO_PATHCONV=1

ADB='D:/android-sdk/platform-tools/adb.exe'
LOCAL_APK="${1:?用法: push_apk.sh <本地 apk> <机上文件名> [期望 sha256]}"
DEST_NAME="${2:?机上文件名，例如 arc_r47_d8e9e9a5.apk}"
WANT_SHA="${3:-}"

CHUNK=268435456
WORKDIR='.tmp/r47/push'
REMOTE_DIR='/data/local/tmp/arc_push'
DL_DIR='/sdcard/Download'
DEADLINE=$(( $(date +%s) + 6600 ))   # 110 分钟后自己放弃，免得被后台任务硬杀
MAXTRY=20

log() { echo "[$(date +%H:%M:%S)] $*" >&2; }

# adb devices 的分隔符是 TAB，序列号里可能有空格 ⇒ 按 TAB 切
device_serials() {
  "$ADB" devices 2>/dev/null | tr -d '\r' | awk -F'\t' '$2=="device"{print $1}'
}

# 从 adb devices 里挑一个真的能 shell 的序列号；一个都没有就返回 1
pick_usable_serial() {
  local s
  while IFS= read -r s; do
    [ -n "$s" ] || continue
    if "$ADB" -s "$s" shell 'echo ok' >/dev/null 2>&1; then
      printf '%s\n' "$s"
      return 0
    fi
    log "序列号 [$s] 在 adb devices 里但 shell 探不通，跳过"
  done < <(device_serials)
  return 1
}

# 阻塞到有可用设备；成功把序列号打到 stdout，超时返回 1。日志走 stderr。
wait_device() {
  local s
  while :; do
    s=$(pick_usable_serial) && { printf '%s\n' "$s"; return 0; }
    [ "$(date +%s)" -lt "$DEADLINE" ] || return 1
    log "等设备中…（adb devices 里没有能 shell 的设备）"
    sleep 10
  done
}

# 每次要用设备前都重新解析：mDNS 名字会变，也可能有重名/失效条目
ensure_device() {
  local s
  s=$(pick_usable_serial) && { S="$s"; return 0; }
  log "当前没有能用的设备 → 等它回来"
  s=$(wait_device) || return 1
  S="$s"
  log "设备回来了：$S"
  return 0
}

# 机上某文件字节数；取不到就空
remote_size() {
  local v
  v=$("$ADB" -s "$S" shell "stat -c %s $1" 2>/dev/null | tr -d '\r' | head -1)
  case "$v" in ''|*[!0-9]*)
    v=$("$ADB" -s "$S" shell "ls -l $1" 2>/dev/null | tr -d '\r' | awk '{print $5}' | head -1) ;;
  esac
  case "$v" in ''|*[!0-9]*) echo "" ;; *) echo "$v" ;; esac
}

# 在机上跑一条命令；失败就重解析设备并重试。命令输出走 stdout，失败原因走 stderr。
run_on_device() {
  local desc="$1" cmd="$2" try=0 out rc
  while :; do
    try=$((try+1))
    [ "$try" -le "$MAXTRY" ] || { log "$desc 连续失败 $MAXTRY 次，放弃"; return 1; }
    ensure_device || { log "等设备超时，放弃"; return 1; }
    out=$("$ADB" -s "$S" shell "$cmd" 2>&1); rc=$?
    if [ "$rc" -eq 0 ]; then
      printf '%s\n' "$out" | tr -d '\r'
      return 0
    fi
    log "$desc 失败（rc=$rc，第 $try 次）：$(printf '%s' "$out" | tr -d '\r' | tail -1)"
    sleep 5
  done
}

[ -f "$LOCAL_APK" ] || { log "本地包不存在：$LOCAL_APK"; exit 2; }

log "算本地 sha256…"
LOCAL_SHA=$(sha256sum "$LOCAL_APK" | awk '{print $1}')
LOCAL_BYTES=$(stat -c %s "$LOCAL_APK")
log "本地 $LOCAL_BYTES 字节 sha256=$LOCAL_SHA"
if [ -n "$WANT_SHA" ] && [ "$WANT_SHA" != "$LOCAL_SHA" ]; then
  log "期望 sha256=$WANT_SHA 与本地不符，停手"
  exit 3
fi

mkdir -p "$WORKDIR"
rm -f "$WORKDIR"/part*
log "切分 ${CHUNK} 字节分片…"
split -b "$CHUNK" -d -a 2 "$LOCAL_APK" "$WORKDIR/part"
NCHUNK=$(ls -1 "$WORKDIR"/part* | wc -l | tr -d ' ')
TOT=$(python -c "import os,sys;print(sum(os.path.getsize(p) for p in sys.argv[1:]))" "$WORKDIR"/part*)
log "分片 $NCHUNK 个，合计 $TOT 字节"
[ "$TOT" = "$LOCAL_BYTES" ] || { log "分片合计与包大小不符，停手"; exit 4; }

log "等设备…"
ensure_device || { log "等设备超时，放弃"; exit 5; }
log "设备：$S"
run_on_device "建远端目录" "mkdir -p $REMOTE_DIR" >/dev/null || exit 6

# 小文件探针：3.7 GB 级推包不许裸推。先推几字节到同一目录并核到，
# 确认远端路径没被 Git Bash 改写（那种情况下 adb 照样打 "1 file pushed" 的统计）。
PROBE="$WORKDIR/_probe"
printf 'arc-probe\n' > "$PROBE"
probe_want=$(stat -c %s "$PROBE")
try=0
while :; do
  try=$((try+1))
  [ "$try" -le "$MAXTRY" ] || { log "探针连续失败 $MAXTRY 次，放弃"; exit 6; }
  ensure_device || { log "等设备超时，放弃"; exit 6; }
  out=$("$ADB" -s "$S" push "$PROBE" "$REMOTE_DIR/_probe" 2>&1); rc=$?
  got=$(remote_size "$REMOTE_DIR/_probe")
  if [ "$rc" -eq 0 ] && [ "$got" = "$probe_want" ]; then
    log "探针 $probe_want 字节落上了，远端路径没被改写"
    break
  fi
  case "$out" in
    *'Program Files'*|*'secure_mkdirs'*|*'cannot stat'*)
      log "探针失败且是路径被改写：$(printf '%s' "$out" | tr -d '\r' | tail -2)"
      log "停手 —— 这种情况重试没用"
      exit 6 ;;
  esac
  log "探针没落上（rc=$rc 机上=${got:-无}）：$(printf '%s' "$out" | tr -d '\r' | tail -1)"
  sleep 5
done
run_on_device "删探针" "rm -f $REMOTE_DIR/_probe" >/dev/null || true

# 推分片（可续推）：机上已有且字节数对得上就跳过
n=0
for f in "$WORKDIR"/part*; do
  b=$(basename "$f")
  want=$(stat -c %s "$f")
  n=$((n+1))
  try=0
  while :; do
    try=$((try+1))
    [ "$try" -le "$MAXTRY" ] || { log "$b 连续失败 $MAXTRY 次，放弃"; exit 7; }
    ensure_device || { log "等设备超时，放弃"; exit 7; }
    got=$(remote_size "$REMOTE_DIR/$b")
    if [ "$got" = "$want" ]; then
      if [ "$try" -eq 1 ]; then
        log "[$n/$NCHUNK] $b 机上已有 $got 字节，跳过"
      else
        log "[$n/$NCHUNK] $b 补推后 $got 字节，对上"
      fi
      break
    fi
    out=$("$ADB" -s "$S" push "$f" "$REMOTE_DIR/$b" 2>&1); rc=$?
    got=$(remote_size "$REMOTE_DIR/$b")
    if [ "$rc" -eq 0 ] && [ "$got" = "$want" ]; then
      log "[$n/$NCHUNK] $b 推好（$want 字节）"
      break
    fi
    log "[$n/$NCHUNK] $b 没推上（rc=$rc 机上=${got:-无}）：$(printf '%s' "$out" | tr -d '\r' | tail -1)"
    sleep 5
  done
done

log "机上拼包（3.7 GB，几十秒）…"
run_on_device "拼包" "cat $REMOTE_DIR/part* > $REMOTE_DIR/assembled.apk" >/dev/null || exit 9

log "机上 sha256…"
GOT_SHA=$(run_on_device "机上 sha256sum" "sha256sum $REMOTE_DIR/assembled.apk" | awk '{print $1}')
log "机上 sha256=$GOT_SHA"
[ "$GOT_SHA" = "$LOCAL_SHA" ] || { log "机上哈希与本地不符，停手（不拷进 Download）"; exit 10; }

log "拷进 $DL_DIR/$DEST_NAME"
run_on_device "拷进 Download" "cp $REMOTE_DIR/assembled.apk $DL_DIR/$DEST_NAME" >/dev/null || exit 11

DL_SHA=$(run_on_device "Download 哈希" "sha256sum $DL_DIR/$DEST_NAME" | awk '{print $1}')
log "Download 里的 sha256=$DL_SHA"
[ "$DL_SHA" = "$LOCAL_SHA" ] || { log "Download 里的哈希不符，停手"; exit 12; }

log "清 $REMOTE_DIR（只留 Download 那一份）"
run_on_device "清远端临时目录" "rm -rf $REMOTE_DIR" >/dev/null || log "（清 $REMOTE_DIR 失败，不影响交付）"

log "DONE sha256=$LOCAL_SHA bytes=$LOCAL_BYTES file=$DL_DIR/$DEST_NAME"
