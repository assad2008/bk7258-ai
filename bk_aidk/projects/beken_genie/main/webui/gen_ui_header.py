#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 webui/index.html 转成 C 头文件里的字符串常量。

用法:
    python webui/gen_ui_header.py

输出: main/http_config_server_ui.h  (定义 s_index_html[])
改完 index.html 后重新运行一次, 然后重新编译固件。
"""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "index.html")
DST = os.path.join(os.path.dirname(HERE), "http_config_server_ui.h")


def c_escape(line: str) -> str:
    out = []
    for ch in line:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\t":
            out.append("\\t")
        elif ord(ch) < 0x20 or ord(ch) == 0x7F:
            out.append("\\%03o" % ord(ch))
        else:
            out.append(ch)
    return "".join(out)


def main() -> int:
    with open(SRC, "r", encoding="utf-8") as f:
        html = f.read()

    # 归一化换行, 去掉行尾空白, 避免把 CRLF 带进固件
    html = html.replace("\r\n", "\n").replace("\r", "\n")
    lines = [ln.rstrip() for ln in html.split("\n")]
    while lines and lines[-1] == "":
        lines.pop()

    # C 字符串里 "??" 开头会被当成 trigraph, 极少见但顺手规避
    body = []
    for ln in lines:
        esc = c_escape(ln).replace("??", "?\\?")
        body.append('"%s\\n"' % esc)

    parts = [
        "/*",
        " * 自动生成, 请勿手改。",
        " * 源文件: main/webui/index.html",
        " * 重新生成: python main/webui/gen_ui_header.py",
        " */",
        "#ifndef HTTP_CONFIG_SERVER_UI_H",
        "#define HTTP_CONFIG_SERVER_UI_H",
        "",
        "static const char s_index_html[] =",
    ]
    parts.extend(body)
    parts.append(";")
    parts.append("")
    parts.append("#endif /* HTTP_CONFIG_SERVER_UI_H */")
    parts.append("")

    text = "\n".join(parts)
    with open(DST, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)

    print("wrote %s (%d bytes html -> %d bytes header)"
          % (DST, len(html.encode("utf-8")), len(text.encode("utf-8"))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
