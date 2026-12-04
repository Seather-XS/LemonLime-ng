<a href="https://project-lemonlime.github.io/Project_LemonLime/"><img src="assets/icons/lemon-lime.png" align=right /></a>

# LemonLime-ng

LemonLime-ng 是 [Project LemonLime](https://github.com/Project-LemonLime/Project_LemonLime) 的一个分支，适合用 gengen 工作流组织的比赛。它保留了原有的评测流程，也提供赛区管理、题面编辑和一键打包；比赛资料按“比赛—比赛日”整理。

运行需要 Qt 6.8 或更高版本。目前主要在 Windows + MinGW 上开发和测试。

## 快速开始

在 Windows 上构建需要 Qt 6.8+、MinGW 和 Ninja。`build.ps1` 默认使用
`D:\Qt\6.8.3\mingw_64`、`D:\Qt\Tools\mingw1310_64\bin` 和 `C:\mingw64\bin\cmake.exe`；
如果你的安装路径不同，可以通过 `-QtDir`、`-ToolchainBin` 和 `-CmakeBin` 指定。

```powershell
.\build.cmd              # 构建到 build\，产物是 build\lemon.exe
.\build.cmd -NoLto       # 关掉 LTO，链接快很多
.\build.cmd -Package     # 顺便打包成带 Qt 运行库的 zip（放到 dist\）
```

`build.cmd` 是一个方便使用的包装脚本，会以 `-ExecutionPolicy Bypass` 调用 `build.ps1`。也可以直接运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

构建完成后，运行 `build\lemon.exe` 即可。准备分发时，可以运行
`.\package.cmd -OutDir .\out`；脚本会先构建程序，再把 Qt 运行库部署到输出目录。

构建时会用 XeLaTeX 把 [manual/llngmanual.tex](manual/llngmanual.tex) 编译成 PDF 并嵌入程序；如果没装 XeLaTeX，程序仍可构建，只是不含离线手册（也可以加 `-DBUILD_MANUAL=OFF` 跳过）。

其它平台的依赖与构建方式见 [BUILD.md](BUILD.md)。

## 基本使用

通常从新建比赛和比赛日开始，再添加试题并进行评测。比赛日目录大致如下：

```text
<比赛日>/
  problem/<题>/{data,down,graders,generator}
  answers/<赛区>/<选手>/
  statement/
  dist/
```

常用操作：

-   **添加试题**：把测试数据放进 `problem/<题>/data/`，再用「从 problem 自动配置试题」登记试题和测试点。
-   **编写题面**：在「题面」选项卡中写 Markdown。安装 pandoc 和 xelatex 并加入 `PATH` 后，可以用内置的 ccpc 或 noi 模板导出 PDF。
-   **生成数据**：把 `gen.cpp` 和 `sol.cpp` 放进 `problem/<题>/generator/`，然后在「数据」选项卡生成测试点和样例。
-   **导出文件**：在「导出」选项卡中打包选手目录、测试数据或选手代码，也可以导出洛谷格式的数据包。

需要更详细的操作说明，请查看[在线用户手册](https://github.com/Seather-XS/LemonLime-ng/wiki)。也可以在软件中选择“帮助 → 指南 → 用户手册”导出并打开离线 PDF；手册源文件见[本地手册](manual/llngmanual.tex)。

## 许可

本项目按 GPL-3.0-or-later 授权，见 [LICENSE](LICENSE)。

```
Copyright (c) 2019-2022 Project LemonLime.

Copyright (c) 2020 Itay Grudev (@itay-grudev): SingleApplication (MIT)

Copyright (c) 2020 Qv2ray Development Group (@Qv2ray): Design of Translator/Log, Project Structure and CI files (GPLv3)
```
