Arcaea 离线练习工具 第一版

先确认手里是哪一份：本包 APK 的校验值开头是 a8e056e8，完整值见 CHECKSUMS.txt。
开头不是这个的（比如更早的 6b69f05b、c2839299 那两份）是旧版，装上本包覆盖即可，覆盖安装不掉进度。

一、这个文件夹里有什么
  Arcaea_practice_v1.apk   安装包，装到手机上用
  install-phone.bat        电脑上双击它，自动装到已连接的手机
  install-phone.ps1        上面那个按钮实际执行的脚本，不用单独打开
  CHECKSUMS.txt            校验值，用来确认文件没坏
  README.txt               本文件

二、装到手机上
准备：64 位安卓手机，Android 7.0 以上，手机留够 8 GB 空闲空间。

方式 A（最省事，用电脑）
  1 把整个文件夹解压到电脑上，不要只在压缩软件里双击预览
  2 手机打开「开发者选项 - USB 调试」，用数据线连电脑
  3 双击 install-phone.bat，等它显示「安装成功」就完成了
  4 如果提示找不到手机或被拦住，改用方式 B

方式 B（只用手机）
  1 把 Arcaea_practice_v1.apk 传到手机里，数据线拷贝或手机自带的互传都行
  2 在手机上点开这个文件，允许「安装未知来源应用」，按提示装

关于手机上已经有的 Arcaea：这个工具是一个独立的应用，和你已经装的官方版不冲突，
两个可以并存。它不会覆盖官方版，也不会读取或改动官方版里的东西，两边的进度各算各的。
只有一种情况会被拦住：手机上已经装过另一个同名的旧版本，比如我们更早发给你的那份。
那种情况会提示「签名不一致」，必须先把那个旧的卸载掉才能装，而卸载会连带删掉那个
应用在本地存的进度，动手前先确认账号已绑定、进度已同步，或者接受在这台设备上重存。

三、装好之后怎么用
  1 打开手机里的 Arcaea，进「设定」，就是齿轮图标那一页，页签栏里会多出一个 Practice
  2 回到选曲界面，把光标停在想练的那首歌上，不用点开始，也不用进歌里
  3 再回 Practice 页，「当前选中」那一行会显示这首歌的名字；要是还写着「未读到」，
    就是第 2 步没做到，回去把光标移到一首歌上再来
  4 选要练的那一段时间：整首，或者只取其中一段，比如某个副歌、某句跟不上
  5 想慢练就填一个倍速，例如 0.8、0.7
  6 点生成。期间画面会变暗，中间出现游戏自己的白色徽记，生成完自动消失。
    区间长的会慢，等它就好，别切到后台
  7 生成完，在曲库里点那张 practise 瓦片就能开打，不用重启游戏，断网也能反复打。
    同一首可以存好几张不同段落、不同倍速的练习谱
  8 不想练了：Practice 页里有批量删除，一次清掉你自己生成过的练习谱，腾出空间

那张 practise 瓦片装完第一次进曲库就能看到它，这时候点它没反应是正常的，里面还没有
东西。等你生成过第一张练习谱，它才点得开。

四、这版能做什么
任意时间段切片练，整段或某段慢速，生成期间的进度提示，告诉你这张谱有多少物件，
批量删除。

这一版修好的一处：有 8 首歌的 Beyond 档其实是另一首曲子（轴心危机 → Axium
Divergence，dropdead → overdead.，pragmatism → PRAGMATISM -RESURRECTION-，
ignotus → Ignotus Afterburn，redandblue → Red and Blue and Green，
singularity → Singularity VVVIP，viciousheroism → Vicious [ANTi] Heroism，
last → Last | Moment）。以前给这类 Beyond 档生成练习谱，练到的却是本体那首——
放的曲子、显示的曲名和曲绘、音符流速都按本体来，尾段还会被悄悄切掉一截
（pragmatism 那首差 33 秒）。现在全部按你自己选的那一档算。

还有一处：以前每次进游戏，这个工具都会把游戏自己的曲目清单重新抄一遍交回去，哪怕你
一张练习谱都还没生成。现在没东西要加就原样不动它。第一次进游戏闪退那件事，原因还没有
查实，只是改完之后这台测试机第一次进游戏没有再闪退，所以不能保证每台手机都不闪退；
如果你那边还会出现，请照第七节把那份记录发回来，那条记录是这个问题唯一的线索。

五、遇到问题
  设定页里没有 Practice 页签：先确认进的是设定页，不是主菜单。确实没有的话，
    说明装的是更早那份，装上本包覆盖即可。
  「当前选中」显示「未读到」：先按第三节第 2、3 步做一遍。这样还是未读到，才是装了旧版。
  practise 瓦片点下去没反应：里面还没有练习谱，正常的。先生成一张再点。
  游戏打不开或闪退：先确认装的是这个文件夹里的 apk，且手机是 64 位系统。
    还是闪退的话，按第七节把那份记录发回来，这个问题没有那条记录查不了。
  生成很久没出来：把区间缩短一些，区间越长越慢。
  提示空间不足：先清手机存储；不练的练习谱用批量删除清掉。
  install-phone.bat 一闪而过：改用方式 B，把 apk 传到手机里点开安装。
  想确认文件没坏：电脑按 Win+R，输入 cmd，执行
    certutil -hashfile Arcaea_practice_v1.apk SHA256
    结果应与 CHECKSUMS.txt 里的一模一样。

六、请注意
  本包对应 Arcaea 7.0.1f，游戏升到新版本后这个包就不能用了，需要等新包。
  仅供个人离线练习使用，请勿上传到公开站点，请勿用于任何分发或盈利。
  它不读取也不改动官方原谱面文件，生成的练习谱只存在你自己手机本地。
  练习功能本身不需要网络；但第一次进游戏时，游戏自己的登录和更新流程照常需要联网。
  这版没有联机分数，也没有成绩上传，练习记录只在你手机里。

七、反馈问题时请带上
  手机型号和安卓版本，你选了哪首歌、哪一段时间、什么倍速，
  以及屏幕上出现的那句原文提示，拍照即可。
  如果是闪退，再带上一样东西：用手机自带的「文件管理」，按这个路径进去
    Android / data / moe.inf.arc / files / ArcHelper / logs
  把里面日期最新的那个文件（名字开头是 ArcHelper-）发回来。它记的是你这台
  手机上实际发生过什么，有没有网络都能查到，发回来也不影响游戏继续用。

English

This tool is a separate app. It does not replace or touch an existing Arcaea install, and
the two keep their own progress. Only an older copy with the same package name but a
different signature will block the install ("signatures differ") - that one has to be
uninstalled first, and uninstalling erases its local progress, so sync your account before.

Needs a 64-bit phone, Android 7.0 or newer, 8 GB free. Extract the whole folder (don't just
preview it inside the archive tool), connect the phone with USB debugging on and double-click
install-phone.bat; or copy Arcaea_practice_v1.apk onto the phone and tap it to install.

How to use: open Settings, the page behind the gear icon, and tap the Practice tab there -
the main menu has no practice button. Put the cursor on a song in song select without
starting it, then the Practice page shows that song's name. Pick a time range, optionally a
slower speed like 0.8, and generate. The screen dims while it works; when it finishes, open
the practise tile in the song list and play - no restart, works offline, and you can keep
several practice charts per song at different sections and speeds. On a fresh install that
tile is already visible and does nothing while it is empty; generate one chart first. Bulk
delete on the Practice page clears only the charts you generated.

Works in this build: slicing, slow-down, progress feedback, object counts, bulk delete.

Fixed in this build: eight songs whose Beyond chart is really a different track - Axium Crisis →
Axium Divergence, dropdead → overdead., pragmatism → PRAGMATISM -RESURRECTION-, ignotus →
Ignotus Afterburn, redandblue → Red and Blue and Green, singularity → Singularity VVVIP,
viciousheroism → Vicious [ANTi] Heroism, last → Last | Moment. Practice charts made from those
used to carry the base song's music, title, jacket and scroll speed, and quietly cut the ending
off (33 seconds short on pragmatism). They now follow the chart you actually picked.

One more change: the tool used to rewrite the game's own song list on every launch, even when
you had not generated a single practice chart. It now leaves it alone when there is nothing to
add. We still have not proven what makes the game close by itself on the first run; after this
change the test phone got through its first run without closing, which is not a promise that it
never happens on another phone. If it does, send the log file described below - it is the only
clue this problem has.

Matches Arcaea 7.0.1f only. For personal offline practice; do not re-host or redistribute.
Official charts are never modified and generated charts stay on your own phone. Practice
needs no network, but the game's own first-run login does. No online scores.

Reporting a problem: phone model, Android version, which song, range and speed you picked,
and a photo of the exact message on screen. If the game closes by itself, also send the
newest file from Android / data / moe.inf.arc / files / ArcHelper / logs (its name starts
with ArcHelper-). It records what actually happened on your phone and cannot be replaced
by a description.
