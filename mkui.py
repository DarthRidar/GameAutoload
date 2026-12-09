#!/usr/bin/env python3
d = open("ui.html", "rb").read()
rows = [", ".join(str(b) for b in d[i:i + 24]) for i in range(0, len(d), 24)]
open("ui.h", "w").write("static const unsigned char ui_html[] = {\n" + ",\n".join(rows) +
                        "\n};\nstatic const unsigned int ui_html_len = %d;\n" % len(d))
