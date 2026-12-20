#!/system/bin/sh
# ChargePilot-tide: manual OEM bypass A/B/A observation for PJX110.
# No files created, no background service, no writes to power_supply or oplus_chg.
(
set +e
set +u
PATH=/system/bin
export PATH
unset TZ
umask 077
say() { printf '%s\n' "$*"; }
stop() { say "$*"; exit 1; }
trap 'echo "观察已中断。如已打开原生旁路，请在原入口恢复原设置。"; exit 130' HUP INT TERM
say 'Tide · 一加 PJX110 原生 PLC 对照 2.1'
mode=${1:-compare}
case "$mode" in compare|snapshot) :;; *) stop '仅支持 compare 或 snapshot。';; esac
say '只读，三段均按计划时间标记。脚本不能检测你是否按时切换。'
[ "$(id -u 2>/dev/null)" = 0 ] || stop '[R1] 请在 MT 使用 ROOT 权限执行。'
for tool in getprop date sleep awk uname dd; do command -v "$tool" >/dev/null 2>&1 || stop "[R2] 缺少 $tool"; done
case "$(getprop ro.product.brand)" in [Oo][Nn][Ee][Pp][Ll][Uu][Ss]) :;; *) stop '[R3] 仅适用于一加 PJX110。';; esac
release=$(uname -r)
[ "$(getprop ro.product.model)" = PJX110 ] && [ "$(getprop ro.product.device)" = OP5D06L1 ] &&
[ "$(getprop ro.board.platform)" = pineapple ] && [ "$(getprop ro.build.version.release)" = 15 ] &&
[ "${release%%-*}" = 6.1.118 ] || stop '[R4] 机型、平台或固件不匹配。'
psroot=/sys/class/power_supply
op=/sys/class/oplus_chg
# Validated short scalar values only. Do not dump unknown attributes or arbitrary text.
read1() {
  v=''
  { IFS= read -r v < "$1" || :; } 2>/dev/null
}
num() {
  read1 "$1"; d=${v#-}
  case "$d" in ''|*[!0-9]*) v='-';; *) [ "${#d}" -le 9 ] || v='-';; esac
}
status() {
  read1 "$psroot/battery/status"
  case "$v" in Charging) st=C;; Discharging) st=D;; Full) st=F;; 'Not charging') st=N;; *) st='-';; esac
}
num "$psroot/usb/online"; [ "$v" = 1 ] || stop '[P1] 请连接有线充电器并先关闭原生旁路。'
status; case "$st" in C|F|N) :;; *) stop '[P2] 初始状态不明确或正在放电，暂不比较。';; esac
plc() {
  read1 "$op/common/plc"
  case "$v" in status=[0-9]|status=[0-9][0-9]|status=[0-9][0-9][0-9]) v=${v#status=};; *) v='-';; esac
}
# The OEM proc reader subtracts *off but copies from the start of its buffer.
# Android mksh read uses one-byte reads. Request the complete record in one syscall.
protocol() {
  local path=/proc/charger/plc/current_protocol left right
  [ -e "$path" ] || { v=路径不可见; return; }
  v=$(dd if="$path" bs=128 count=1 2>/dev/null) || { v=读取失败; return; }
  case "$v" in '') v=空值; return;; NULL) v=无协议对象; return;; esac
  left=${v%%\[*}; right=${v#*\[}; right=${right%\]}
  case "$left" in BC1.2) :;; *[!A-Za-z0-9_-]*) v=格式不符; return;; esac
  case "$right" in *[!A-Za-z0-9_-]*) v=格式不符; return;; esac
  [ -n "$left" ] && [ -n "$right" ] && [ "${#left}" -le 16 ] && [ "${#right}" -le 16 ] &&
    [ "$v" = "$left[$right]" ] || v=格式不符
}
# Keep only the PJX110 software version, never a fingerprint or arbitrary build text.
firmware=未识别
for prop in ro.build.display.id ro.build.version.ota; do
  ver=$(getprop "$prop" 2>/dev/null)
  case "$ver" in PJX110_15.0.0.*) :;; *) continue;; esac
  patch=${ver#PJX110_15.0.0.}; patch=${patch%\(CN01\)}
  case "$patch" in ''|*[!0-9]*) continue;; esac
  [ "${#patch}" -le 4 ] || continue
  firmware=$ver; break
done
# Do not print arbitrary OEM text or the caller field in the SOC configuration.
slow() {
  read1 "$op/battery/slow_chg_en"
  case "$v" in ''|*[!0-9,]*|,*|*,|*,,*) v='-'; return;; esac
  local IFS=,
  set -- $v
  [ "$#" = 4 ] && [ "${#1}" -le 3 ] && [ "${#2}" -le 5 ] && [ "${#4}" -le 8 ] &&
    { [ "$3" = 0 ] || [ "$3" = 1 ]; } || v='-'
}
say "固件：$firmware"
plc; say "原厂 PLC 初始状态码：$v（- 为缺失或格式不同）"
protocol; say "PLC 协议 / 驱动：$v"
num "$op/common/protocol_type"; say "原厂协议码：$v"
num "$op/usb/fast_chg_type"; say "快充类型：$v"
num "$op/battery/voocchg_ing"; say "VOOC 充电标志：$v"
num "$op/common/adapter_power"; say "适配器能力原值：$v（不是实时功率）"
[ "$mode" != snapshot ] || exit 0
say '保留系统保护，不必刻意充满或升温。系统不允许开启时不要强行测试。'
num "$psroot/battery/current_now"; [ "$v" != '-' ] || stop '[P3] 无法读取电池电流原值。'
# Wall-clock schedule is also visible to the tester. Reject gaps instead of relabelling samples.
set -- $(date '+%s %H %M %S')
[ "$#" -eq 4 ] || stop '[T1] 不能读取手机时间。'
start=$1
clock=$(( (${2#0} * 60 + ${3#0}) * 60 + ${4#0} ))
delay=$((45 + (30 - (clock+45)%30)%30))
on=$((start+delay))
clock_at() {
  tick=$(((clock+delay+$1+86400)%86400))
  printf '%02d:%02d:%02d' "$((tick/3600))" "$((tick/60%60))" "$((tick%60))"
}
ton=$(clock_at 0); toff=$(clock_at 30); done_time=$(clock_at 60)
say '【先确认】找不到游戏内原生旁路开关就不用测。请勿更改极速充或其他选项。'
say '现在回游戏，保持同一静止场景、同一充电器。请记住以下手机时间：'
say "  现在       旁路关（A1）"
say "  $ton   手动打开原生旁路（B）"
say "  $toff   手动关闭原生旁路（A2）"
say "  $done_time   返回 MT 查看结果"
say '请留着 MT 运行，不用回到 MT 切换。不按时或没有切换请勿作为有效对照。'
say '如果手机异常发热、系统提示不适用或功能自行关闭，请停止并恢复原设置。'
# Bounded observations stay in memory; the only output is the terminal.
rows=''; last=$start
sample() {
  num "$psroot/usb/online"; [ "$v" = 1 ] || stop '[P4] USB 在线状态变化，不能比较；请恢复原设置。'
  status
  row="$1 $2 $st"
  for key in "$psroot/battery/current_now" "$psroot/battery/charge_counter" "$psroot/battery/temp" \
    "$op/battery/cool_down" "$op/usb/fast_chg_type" "$op/battery/fast_charge" \
    "$op/battery/mmi_charging_enable" "$op/usb/otg_online" "$psroot/usb/input_current_limit" \
    "$psroot/usb/voltage_now" "$psroot/usb/current_now" "$psroot/battery/input_suspend" \
    "$psroot/battery/charging_enabled" "$psroot/battery/charge_disable" \
    "$psroot/battery/bypass_charging" "$op/battery/bypass_charging" "$op/common/bypass_charging" \
    "$psroot/battery/capacity" "$op/common/protocol_type"; do
    num "$key"; row="$row $v"
  done
  plc; row="$row $v"
  protocol; row="$row $v"
  slow; row="$row $v"
  for key in "$op/battery/voocchg_ing" "$op/common/adapter_power" "$op/battery/chip_soc"; do
    num "$key"; row="$row $v"
  done
  num "$psroot/usb/online"; [ "$v" = 1 ] || stop '[P4] USB 在线状态变化，不能比较；请恢复原设置。'
  rows="$rows$row
"
}
now_epoch() {
  now=$(date +%s) || stop '[T1] 时间不可用，请恢复原设置。'
  case "$now" in ''|*[!0-9]*) stop '[T1] 时间异常，请恢复原设置。';; esac
}
# Keep the old 9-sample windows. Observe both gaps separately, not in the medians.
for part in A1 ON B OFF A2; do
  total=9
  case "$part" in
    A1) target=$((on-22));;
    ON) target=$((on-4)); total=6;;
    B) target=$((on+8));;
    OFF) target=$((on+26)); total=6;;
    A2) target=$((on+38));;
  esac
  n=0
  while [ "$n" -lt "$total" ]; do
    now_epoch
    [ "$now" -ge "$last" ] || stop '[T2] 时钟变化，请恢复原设置。'
    gap=$((target-now))
    if [ "$gap" -gt 0 ]; then sleep "$gap" || stop '[T2] 计时被打断，请恢复原设置。'; fi
    now_epoch
    [ "$now" -ge "$target" ] && [ "$now" -le $((target+1)) ] || stop '[T3] MT 可能被后台暂停或时间异常，结果无效。请恢复原设置。'
    last=$now
    sample "$part" "$((now-on))"
    now_epoch
    [ "$now" -le $((target+1)) ] && [ "$now" -ge "$last" ] || stop '[T4] 本轮读数耗时过长，结果无效。请恢复原设置。'
    target=$((target+2)); n=$((n+1))
  done
  [ "$total" = 9 ] && say "已完成 $part · 9 次"
done
printf '%s' "$rows" | awk -v fw="$firmware" '
function trace(p,offset,   i,out) {
  for(i=1;i<=count[p];i++) out=out sprintf("%+d:%s ",val[p,2,i]-offset,val[p,23,i])
  return out
}
function span(p) { return val[p,2,count[p]]-val[p,2,1] }
function med(p,k,    i,j,n,x,a) {
  n=0
  for(i=1;i<=count[p];i++) {
    x=val[p,k,i]; if(x=="-")continue
    j=++n; while(j>1 && a[j-1]+0>x+0){ a[j]=a[j-1];j-- } a[j]=x+0
  }
  if(n<7)return "--"
  return (a[int((n+1)/2)]+a[int((n+2)/2)])/2
}
function states(p,k,   i,x,seen,list) {
  list=""
  for(i=1;i<=count[p];i++) {
    x=val[p,k,i]; if(seen[x]++)continue
    list=list (list==""?"":"/") x
  }
  return list
}
function delta(p,   i,x,y,up,down) {
  for(i=1;i<=count[p];i++) {
    x=val[p,5,i]; if(x=="-")return "--";
    if(i>1 && x+0<y+0)down=1
    if(i>1 && x+0>y+0)up=1
    y=x
  }
  return sprintf("%+.0f",y-val[p,5,1]) (up && down ? "波动" : "")
}
function show(k,name,method,   a,b,c) {
  a=method?med("A1",k):states("A1",k)
  b=method?med("B",k):states("B",k)
  c=method?med("A2",k):states("A2",k)
  if((a=="-"&&b=="-"&&c=="-")||(a=="--"&&b=="--"&&c=="--"))return
  print name "  " a " | " b " | " c
}
{
 if (NF!=28) {bad=1;next}
 p=$1; n=++count[p]; for(i=2;i<=NF;i++)val[p,i,n]=$i
 if ($23=="-") missing=1
 else if (ncode[$23]++==0) codes++
}
END {
 if(bad || count["A1"]!=9 || count["B"]!=9 || count["A2"]!=9 || count["ON"]!=6 || count["OFF"]!=6) {print "[T5] 数据不完整";exit 3}
 print "\n【请截图】计划  A1 关 | B 开 | A2 关"
 print "固件  " fw
 print "每段 9 次；电流、温度和电压为中位原值"
 print "跨度(秒)  " span("A1") " | " span("B") " | " span("A2")
 print "PLC 状态码  " states("A1",23) " | " states("B",23) " | " states("A2",23)
 print "开附近 秒:码  " trace("ON",0)
 print "关附近 秒:码  " trace("OFF",30)
 print (missing ? "PLC 采样有缺失，不作开关判断。" : codes==1 ? "39 次 PLC 回读相同，未捕获状态切换。" : "捕获 PLC 码变化，不等于供电路径切换。")
 show(24,"PLC 协议",0);show(21,"电量 %",0);show(28,"芯片 SOC",0);show(22,"原厂协议码",0);show(25,"慢充设置原值",0)
 show(26,"VOOC 充电标志",0);show(27,"适配器能力原值",0)
 show(3,"电池状态",0);show(4,"电池电流",1)
 print "电量计增量  " delta("A1") " | " delta("B") " | " delta("A2")
 show(6,"温度原值",1);show(7,"cool_down",0);show(8,"快充类型",0);show(9,"快充标志",0)
 show(10,"MMI",0);show(11,"otg_online",0);show(12,"USB 上限",0);show(13,"USB 电压",1);show(14,"USB 电流",1)
 show(15,"input_suspend",0);show(16,"charging_enabled",0);show(17,"charge_disable",0)
 show(18,"电池旁路候选",0);show(19,"厂商旁路候选",0);show(20,"公共旁路候选",0)
 print "C 充电 / N 未充电 / D 放电 / F 已满"
 print "斜杠表示段内多种值，短横线表示缺失。"
 print "仅反映读数变化，不能证明真旁路。"
}' || stop '[T5] 无法汇总。请确认原生设置已恢复。'
say '请确认是否按时完成 关→开→关，并恢复自己的原有设置。'
exit 0
)
