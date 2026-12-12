"""Render the versioned annotation index as XeLaTeX verbatim listings."""

import argparse
import hashlib
import json
from collections import defaultdict
from pathlib import Path


PROJECT = Path(__file__).resolve().parent
REPOSITORY = PROJECT.parents[1]
MODULES = {
    "M0": "工程、构建和实验入口",
    "M1": "DSP 类型与滤波、频谱内核",
    "M2": "通带链路与课程波形",
    "M3": "专业接收实验与检查",
    "M4": "CUDA 内核及资源口径",
    "M5": "原文件、语音、媒体和实时业务",
    "M6": "公共分帧与复基带物理层",
    "M7": "界面、仪器、显示和交付验证",
    "M8": "实验记录、同步回放与通信分组复算",
}
ESCAPES = {
    "\\": r"\textbackslash{}",
    "{": r"\{",
    "}": r"\}",
    "$": r"\$",
    "&": r"\&",
    "#": r"\#",
    "%": r"\%",
    "_": r"\_",
    "~": r"\textasciitilde{}",
    "^": r"\textasciicircum{}",
}


def tex(text):
    return "".join(ESCAPES.get(character, character) for character in text)


def catalogue():
    records = []
    for entry in (PROJECT / "files.txt").read_text(encoding="utf-8").splitlines():
        if entry and not entry.startswith("#"):
            module, path, title, overview = entry.split("|", 3)
            if module not in MODULES:
                raise ValueError(f"Unknown module {module}")
            records.append((module, path, title, overview))
    paths = [record[1] for record in records]
    if len(paths) != len(set(paths)):
        raise ValueError("Repeated source path in files.txt")
    return records


def read_notes():
    sections = {}
    phase_section = None
    for line_number, raw in enumerate(
        (PROJECT / "notes.txt").read_text(encoding="utf-8").splitlines(), start=1
    ):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("[") and line.endswith("]"):
            phase_section = line[1:-1]
            if phase_section in sections:
                raise ValueError(f"notes.txt:{line_number}: repeated source")
            sections[phase_section] = []
            continue
        if phase_section is None or " => " not in line:
            raise ValueError(f"notes.txt:{line_number}: expected selector => annotation")
        selector, note = line.split(" => ", 1)
        if not note.strip():
            raise ValueError(f"notes.txt:{line_number}: empty annotation")
        sections[phase_section].append((selector, note))
    return sections


def bind_notes(path, lines, functions, entries):
    by_symbol = defaultdict(list)
    for start, end, symbol in functions:
        by_symbol[symbol].append((start, end))
    groups = defaultdict(list)
    covered = set()
    problems = []
    for selector, note in entries:
        if selector.startswith(">"):
            needle = selector[1:].strip()
            matches = [line for line, text in enumerate(lines, 1) if needle in text]
            if len(matches) != 1:
                problems.append(f"{path}: {selector} matched {len(matches)} lines")
                continue
            groups[matches[0]].append((f"第 {matches[0]} 行", note))
            continue
        if selector.startswith("L") and selector[1:].isdigit():
            start = int(selector[1:])
            if not 1 <= start <= len(lines):
                problems.append(f"{path}: invalid source line {start}")
                continue
            groups[start].append((f"第 {start} 行", note))
            continue
        markers = []
        for symbol in selector.split(","):
            key = symbol.strip()
            if key not in by_symbol:
                problems.append(f"{path}: no indexed routine {key}")
                continue
            for start, end in by_symbol[key]:
                markers.append((start, end, key))
                covered.add((start, end, key))

        # An annotation may explain adjacent helpers together. Separate distant
        # definitions so the note stays near the source it describes.
        batch = []
        previous_end = 0
        for entry in sorted(markers):
            begin, end, _ = entry
            if batch and begin - previous_end > 12:
                append_group(groups, batch, note)
                batch = []
            batch.append(entry)
            previous_end = end
        if batch:
            append_group(groups, batch, note)
    for start, end, name in functions:
        if (start, end, name) not in covered:
            problems.append(f"{path}:{start} {name}")
    return groups, len(covered), problems


def append_group(groups, batch, note):
    positions = "、".join(str(start) for start in sorted({entry[0] for entry in batch}))
    groups[batch[0][0]].append((f"第 {positions} 行", note))


def code_span(output, lines, first, last):
    if first > last:
        return
    output.append(r"\begin{SourceCode}[firstnumber=" + str(first) + "]")
    output.extend(lines[first - 1:last])
    output.append(r"\end{SourceCode}")


def generate():
    records = catalogue()
    notes = read_notes()
    index = json.loads((PROJECT / "source-index.json").read_text(encoding="utf-8"))
    paths = {record[1] for record in records}
    if paths != set(index):
        raise ValueError("The source index and catalogue must contain the same paths")
    if set(notes) != paths:
        missing = ", ".join(sorted(paths - set(notes)))
        extra = ", ".join(sorted(set(notes) - paths))
        raise ValueError(f"Missing notes sections: {missing}; unknown sections: {extra}")
    output = []
    line_count = annotation_count = routine_count = 0
    problems = []
    for module, module_title in MODULES.items():
        output.append(r"\sourcechapter{" + module + "}{" + tex(module_title) + "}")
        for stage, path, title, overview in records:
            if stage != module:
                continue
            source = (REPOSITORY / path).read_text(encoding="utf-8-sig")
            digest = hashlib.sha256(source.encode("utf-8")).hexdigest()
            record = index[path]
            if digest != record["sha256"]:
                raise ValueError(f"Source differs from the annotated revision: {path}")
            lines = source.splitlines()
            if len(lines) != record["lines"] or r"\end{SourceCode}" in lines:
                raise ValueError(f"Invalid source span: {path}")
            groups, routines, errors = bind_notes(
                path, lines, record["routines"], notes[path]
            )
            problems.extend(errors)
            if not groups:
                problems.append(f"{path}: no source annotation")
            line_count += len(lines)
            routine_count += routines
            output.append(
                r"\codefile{" + path + "}{" + tex(title) + "}{"
                + str(len(lines)) + "}{" + tex(overview) + "}{" + module + "}"
            )
            next_line = 1
            for line, annotations in sorted(groups.items()):
                code_span(output, lines, next_line, line - 1)
                next_line = line
                for location, annotation in annotations:
                    output.append(r"\codenote{" + tex(location) + "}{" + tex(annotation) + "}")
                    annotation_count += 1
            code_span(output, lines, next_line, len(lines))
    if problems:
        raise ValueError("Annotation index needs attention:\n" + "\n".join(problems))
    return output, (len(paths), line_count, routine_count, annotation_count)


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("output", type=Path)
    args = cli.parse_args()
    output, counts = generate()
    args.output.write_text("\n".join(output) + "\n", encoding="utf-8")
    print("{} source files, {} original lines, {} routines and {} inline notes".format(*counts))


if __name__ == "__main__":
    main()
