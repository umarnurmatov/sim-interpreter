#!/usr/bin/env python3

import json
import math
from pathlib import Path
from xml.etree import ElementTree as ET


REPORT = Path(__file__).with_name("benchmark-results.json")
COLORS = ("#4575a8", "#83afd3", "#399583", "#e6ac49", "#d47844", "#a84f58")


def main():
    reports = json.loads(REPORT.read_text(encoding="utf-8"))
    modes = list(reports[0]["modes"])
    peak = max(row["modes"][mode]["mips"] for row in reports for mode in modes)
    magnitude = 10 ** math.floor(math.log10(peak / 5)) if peak else 1
    step = next(n * magnitude for n in (1, 2, 5, 10) if n * magnitude >= peak / 5)
    ticks = max(1, math.ceil(peak / step))

    group_width = max(220, len(modes) * 34)
    left, top, height = 56, 94, 310
    width = max(720, left + group_width * len(reports) + 24)
    bottom = top + height
    svg = ET.Element("svg", xmlns="http://www.w3.org/2000/svg",
                     viewBox=f"0 0 {width} {bottom + 46}",
                     attrib={"font-family": "sans-serif", "font-size": "15"})

    def label(x, y, text, anchor="start", size=15):
        ET.SubElement(svg, "text", x=str(x), y=str(y), fill="#253245",
                      attrib={"text-anchor": anchor, "font-size": str(size)}).text = text

    def rect(x, y, w, h, color):
        return ET.SubElement(svg, "rect", x=str(x), y=str(y), width=str(w),
                             height=str(h), fill=color)

    rect(0, 0, width, bottom + 46, "white")
    label(left, 32, "Executor throughput (MIPS)", size=23)
    for tick in range(ticks + 1):
        y = bottom - height * tick / ticks
        rect(left, y, group_width * len(reports), 1, "#d9dfe6")
        label(left - 10, y + 5, f"{tick * step:g}", "end")

    bar_width = group_width * 0.8 / len(modes)
    for i, mode in enumerate(modes):
        color = COLORS[i % len(COLORS)]
        x = left + i * 108
        rect(x, 53, 14, 14, color)
        label(x + 20, 65, mode)
        for j, report in enumerate(reports):
            value = report["modes"][mode]["mips"]
            h = height * value / (ticks * step)
            x = left + (j + 0.1) * group_width + i * bar_width
            bar = rect(x, bottom - h, bar_width - 2, h, color)
            ET.SubElement(bar, "title").text = f"{mode}: {value:.2f} MIPS"

    for j, report in enumerate(reports):
        label(left + (j + 0.5) * group_width, bottom + 26,
              Path(report["benchmark"]).stem, "middle")

    output = REPORT.with_suffix(".svg")
    ET.ElementTree(svg).write(output, encoding="utf-8", xml_declaration=True)
    print(output)


if __name__ == "__main__":
    main()
