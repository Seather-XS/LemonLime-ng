<a href="https://project-lemonlime.github.io/Project_LemonLime/"><img src="assets/icons/lemon-lime.png" align=right /></a>

# LemonLime-ng

[Project LemonLime](https://github.com/Project-LemonLime/Project_LemonLime) 的一个分支，面向 gengen 风格的比赛：
在原有评测能力之上，补齐了**赛区**、**题面**与**一键打包**。

需要 Qt 6.8 或更高版本。主要在 Windows + MinGW 上开发与验证。

## 快速开始

Windows 上需要 Qt 6.8+、MinGW 与 Ninja。`build.ps1` 默认使用
`D:\Qt\6.8.3\mingw_64`、`D:\Qt\Tools\mingw1310_64\bin` 和 `C:\mingw64\bin\cmake.exe`；
路径不同时用 `-QtDir` / `-ToolchainBin` / `-CmakeBin` 指定。

```powershell
.\build.cmd              # 构建到 build\，产物是 build\lemon.exe
.\build.cmd -NoLto       # 关掉 LTO，链接快很多
.\build.cmd -Package     # 顺便打包成带 Qt 运行库的 zip（放到 dist\）
```

`build.cmd` 只是用 `-ExecutionPolicy Bypass` 调用 `build.ps1`。不想用包装脚本时：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

构建完成后直接运行 `build\lemon.exe`。要生成可直接分发的完整目录，用
`.\package.cmd -OutDir .\out`（构建并把 Qt 运行库部署到输出目录）。

其它平台的依赖与构建方式见 [BUILD.md](BUILD.md)。

## 基本使用

新建比赛 → 新建比赛日 → 添加试题 → 评测，与上游一致。比赛日目录大致如下：

```text
<比赛日>/
  problem/<题>/{data,down,graders,generator}
  answers/<赛区>/<选手>/
  statement/
  dist/
```

常用操作：

-   **添加试题**：把数据放到 `problem/<题>/data/`，用「从 problem 自动配置试题」一键登记试题与测试点。
-   **题面**：在「题面」选项卡里写 Markdown，用 pandoc + xelatex 编译成 PDF，内置 ccpc / noi 模板（需自行安装二者并加入 `PATH`）。
-   **生成数据**：把 `gen.cpp` 与 `sol.cpp` 放进 `problem/<题>/generator/`，在「数据」选项卡生成测试点与样例。
-   **导出**：在「导出」选项卡打包选手目录 / 测试数据 / 选手代码，也可按洛谷格式打包。

更详细的功能说明见本地用户手册 [manual/llngmanual.tex](manual/llngmanual.tex)（用 xelatex 编译），或[上游在线手册](https://project-lemonlime.github.io/Project_LemonLime/)。

## 许可

本项目按 GPL-3.0-or-later 授权，见 [LICENSE](LICENSE)。

```
Copyright (c) 2019-2022 Project LemonLime.

Copyright (c) 2020 Itay Grudev (@itay-grudev): SingleApplication (MIT)

Copyright (c) 2020 Qv2ray Development Group (@Qv2ray): Design of Translator/Log, Project Structure and CI files (GPLv3)
```
