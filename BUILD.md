## 源码下载

```plain
$ git clone https://github.com/Project-LemonLime/Project_LemonLime.git --recursive
```

### 下载的东西太大了？

`git clone` 的时候，使用 `--depth=1` 可以使下载下来的文件大小减少很多（因为默认情况下它会把所有历史记录全部下载下来）。

### 如果 Github 还是太慢…

你也许可以到 `码云（Gitee）` 去下载。

在很多地区，从 `码云` 下载的速度是从 `Github` 下载的速度的 100 倍。

[这个仓库在码云下的镜像](https://gitee.com/iotang/Project_LemonLime)

## Windows

去 `Releases` 下载就可以了。

### Scoop 用户

添加[第三方 bucket](https://github.com/ChungZH/peach) 即可快速安装与更新

```powershell
scoop bucket add peach https://github.com/ChungZH/peach
scoop install peach/lemon
```

当然如果你装有 Qt 5/6，也可以下载源码编译。

NOTE: XLS 导出是默认关闭的，如需使用，请编译时附加 `-DENABLE_XLS_EXPORT` 启用(Qt6 不可用)。

### 非常重要的提示

由于 Windows 的特殊性，请在下载 `Releases` 后检查 LemonLime 功能的完整性，包括能否探测程序的运行时间和使用内存。不过，如果使用源码构建 LemonLime，这一问题将不会出现，因此推荐使用源码构建 LemonLime。

> 在访问 GitHub 较慢或连接质量较差的地区，下载 Qt 的时间 + 安装 Qt 的时间 + 下载 LemonLime 源代码的时间 + 编译的时间 &lt; 从 Github 上下载可执行文件的时间。
>
> 请使用一个速度较快的国内镜像下载 Qt 。

## Linux

### Arch Linux 系

```bash
## 迅速安装 ##
yay -S lemon-lime # 稳定版本
yay -S lemon-lime-git # 开发版本（提前使用许多新功能！）
# 感谢 @CoelacanthusHex 的支持。

## 使用 CMake ##
sudo pacman -S gcc cmake qt6-base qt6-tools ninja 
cd 源代码的目录
cmake . -DCMAKE_BUILD_TYPE=Release -GNinja 
ninja  # 获得可执行文件 lemon

## 使用 QtCreator ##
sudo pacman -S qtcreator
```

### Debian | Ubuntu 系

```bash
## 使用 CMake ##
sudo apt install build-essential ninja-build qt6-tools-dev-tools qt6-base-dev qt6-tools-dev qt6-l10n-tools libgl1-mesa-dev cmake # Qt6 依赖环境
cd 源代码的目录
cmake . -DCMAKE_BUILD_TYPE=Release -GNinja 
ninja  # 获得可执行文件 lemon

ninja --install # 将其安装到系统中，默认安装位置位于 /usr/local

## 使用 QtCreator ##
sudo apt install qtcreator
```

#### 官方镜像源版本无法支持编译的系统
 - Ubuntu 21.04 以前
 - Debian 11 之前

~~_arbiter 退出了群聊。_~~

### Fedora 系

```bash
## 使用 CMake ##
sudo dnf install cmake qt6-qtbase-devel qt6-qttools-devel qt6-qttools-linguist qt6-qtsvg-devel desktop-file-utils ninja-build
cd 源代码的目录
cmake . -DCMAKE_BUILD_TYPE=Release -GNinja
ninja # 获得可执行文件 lemon

ninja --install # 将其安装到系统中，默认安装位置位于 /usr/local
```

### openSUSE 系

```bash
## 使用 CMake ##
sudo zypper in qt6-base-devel qt6-tools qt6-svg-devel ninja qt6-linguist-devel  # Qt6 依赖环境
cd 源代码的目录
cmake . -DCMAKE_BUILD_TYPE=Release -GNinja # 如使用 make 请删去 -GNinja
ninja # 获得可执行文件 lemon

ninja --install # 将其安装到系统中，默认安装位置位于 /usr/local
```

## etc.

无AppImage可用

**现在是静态编译的时代**

> **注意**：本仓库已移除 `unix/`、`cmake/platforms/` 下的 linux/macos 配置以及 deb/rpm 打包脚本，
> 以下 Linux / macOS 章节仅作历史参考，**仅在 Windows 上构建**。

## macOS

在没有 macOS 机子的情况下写 macOS 支持是一件非常滑稽的事。

设置 `CMAKE_PREFIX_PATH` 应设置为你的 `qt` 安装路径。

对于 Intel CPU 一般在 `/usr/local/Cellar/qt/` 目录下

如果使用 Apple Silicon，`CMAKE_PREFIX_PATH` 应为 `/opt/homebrew/Cellar/qt/<Your qt version>`

```bash
brew install cmake qt ninja
export CMAKE_PREFIX_PATH="/path/to/your/qt"
cmake -DCMAKE_BUILD_TYPE=Release -GNinja .
ninja
```

## 用户手册（PDF）

构建时会用 XeLaTeX 把 [manual/llngmanual.tex](manual/llngmanual.tex) 编译成 PDF 并嵌入程序，“帮助 → 指南 → 用户手册”会把它导出并打开。这需要：

-   TeX 发行版（TeX Live 或 MiKTeX），且 `xelatex` 在 `PATH` 中；
-   Python 与 `pygments`（`minted` 宏包依赖，用于语法高亮）。

没有 `xelatex` 时 CMake 会给出警告并跳过离线手册；也可以用 `-DBUILD_MANUAL=OFF` 显式关闭。只编译手册可以运行 `cmake --build <构建目录> --target manual`，输出为 `<构建目录>/manual/llngmanual.pdf`。
