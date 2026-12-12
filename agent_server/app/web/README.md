# 小艾语音后台前端

`/admin` 调试页的前端源码。**无打包步骤**：FastAPI 直接托管 HTML/CSS/ES Module，
浏览器原生加载，改完刷新页面即可生效。

## 目录结构

```text
web/
├── index.html                  # 页面骨架（/admin 返回的文件）
├── assets/
│   ├── css/
│   │   ├── tokens.css          # 设计变量（颜色、圆角等）
│   │   ├── base.css            # reset、排版、表单控件、按钮
│   │   └── layout.css          # 页头、卡片、状态栏、操作区
│   └── js/
│       ├── main.js             # 入口：组装 API 与视图、绑定事件
│       ├── api.js              # /admin API 客户端 + Token 管理
│       ├── dom.js              # $() 与状态栏
│       ├── format.js           # 纯展示格式化（语速倍率等）
│       └── views/
│           ├── settings-form.js # 音色/语速/音量/人设/模型表单
│           └── voice-preview.js # TTS 试听播放器
└── README.md
```

## 约定

- 页面地址是 `/admin`，所以资源必须用绝对路径 `/admin/assets/...` 引用；
  相对路径会解析到根目录。
- 所有后台请求都经 `api.js`，自动携带 `X-Admin-Token`；Token 只存浏览器
  `localStorage`。401/403 的中文提示集中在 `AdminApi._toError()`。
- 视图只负责 DOM：`settings-form.js` 不调用接口，`main.js` 负责流程。
- 新增样式优先放进现有三个 CSS 文件；新增页面/大组件放 `views/`。
- 静态资源由 `app/main.py` 的 `StaticFiles` 挂载在 `/admin/assets`。
  `main.py` 里显式注册了 `.js` 的 MIME 类型，避免 Windows 注册表把
  JavaScript 报成 `text/plain` 导致 ES Module 被浏览器拒绝。

## 本地调试

在 `agent_server/` 目录下运行：

```bash
MOCK_PIPELINE=1 ADMIN_TOKEN=dev python -m uvicorn app.main:app --port 8771 --reload
```

然后打开 `http://127.0.0.1:8771/admin`，Token 填 `dev`。
