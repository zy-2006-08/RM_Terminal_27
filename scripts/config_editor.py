#!/usr/bin/env python3
"""RM Terminal 图形配置编辑器：填表修改 rm_terminal.conf，校验不过不写文件。"""

from __future__ import annotations

import argparse
import sys
from datetime import datetime
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import config_model as model

try:
    import tkinter as tk
    from tkinter import messagebox, ttk
except ImportError:
    sys.stderr.write(
        "配置编辑器需要 Tkinter。\n"
        "macOS: brew install python-tk（或对应版本的 python-tk@3.x）\n"
        "Ubuntu: sudo apt install python3-tk\n"
    )
    raise SystemExit(1)

VISIBLE_KEYS = ("mqtt_host", "mqtt_port", "udp_port", "video_hwaccel", "video_relay_host")


class ConfigEditor:
    def __init__(self, root: tk.Tk, path: Path):
        self.root = root
        self.path = Path(path)
        self.loaded: model.LoadedConfig | None = None
        self.loading = False
        self.dirty = False
        self.text_vars: dict[str, tk.StringVar] = {}
        self.bool_vars: dict[str, tk.BooleanVar] = {}
        self.enable_vars: dict[str, tk.BooleanVar] = {}
        self.controls: dict[str, tk.Widget] = {}
        self.enum_labels: dict[str, dict[str, str]] = {}
        self.enum_values: dict[str, dict[str, str]] = {}
        self.status_var = tk.StringVar(value="点「保存」才会写入文件。")
        self._build()
        if self._load(initial=True):
            self.root.protocol("WM_DELETE_WINDOW", self._on_close)

    def _build(self) -> None:
        self.root.title("RM 配置")
        self.root.geometry("660x540")
        self.root.minsize(620, 540)
        outer = ttk.Frame(self.root, padding=20)
        outer.pack(fill="both", expand=True)
        outer.columnconfigure(0, weight=1)
        outer.rowconfigure(3, weight=1)
        ttk.Label(outer, text="RM 配置", font=("", 18, "bold")).grid(sticky="w")
        self._wrapped_label(outer, f"配置文件：{self.path}").grid(
            row=1, column=0, sticky="ew", pady=(4, 4)
        )
        ttk.Label(
            outer, text="按项目填写；有错误时不会保存，也不会关闭窗口。"
        ).grid(row=2, column=0, sticky="w", pady=(0, 16))
        page = ttk.Frame(outer)
        page.grid(row=3, column=0, sticky="new")
        page.columnconfigure(1, weight=1)
        for key in VISIBLE_KEYS:
            self._build_field(page, model.FIELD_BY_KEY[key])
        bar = ttk.Frame(outer)
        bar.grid(row=4, column=0, sticky="ew", pady=(12, 0))
        bar.columnconfigure(0, weight=1)
        status = self._wrapped_label(bar, "")
        status.configure(textvariable=self.status_var)
        status.grid(row=0, column=0, sticky="ew", padx=(0, 12))
        ttk.Button(bar, text="保存", command=self._save).grid(row=0, column=1, padx=(0, 8))
        ttk.Button(bar, text="重新载入", command=self._reload).grid(row=0, column=2)
        self.root.bind("<Command-s>", self._save)
        self.root.bind("<Control-s>", self._save)

    def _wrapped_label(self, parent: tk.Widget, text: str) -> ttk.Label:
        label = ttk.Label(parent, text=text, width=1, anchor="w", justify="left")
        label.bind("<Configure>", lambda event: label.configure(wraplength=max(1, event.width)))
        return label

    def _make_input(self, parent: tk.Widget, spec: model.FieldSpec, var: tk.StringVar) -> tk.Widget:
        if spec.kind == "enum":
            labels = [label for _, label in spec.choices]
            self.enum_labels[spec.key] = {value: label for value, label in spec.choices}
            self.enum_values[spec.key] = {label: value for value, label in spec.choices}
            return ttk.Combobox(parent, textvariable=var, values=labels, state="readonly")
        return ttk.Entry(parent, textvariable=var)

    def _build_field(self, parent: tk.Widget, spec: model.FieldSpec) -> None:
        row = VISIBLE_KEYS.index(spec.key)
        ttk.Label(parent, text=spec.label).grid(
            row=row, column=0, sticky="nw", padx=(0, 12), pady=(4, 0)
        )
        ctrl = ttk.Frame(parent)
        ctrl.grid(row=row, column=1, sticky="ew", pady=(0, 12))
        if spec.kind == "bool":
            var = tk.BooleanVar(value=False)
            self.bool_vars[spec.key] = var
            widget = ttk.Checkbutton(ctrl, text="开启", variable=var)
            widget.pack(anchor="w")
            var.trace_add("write", self._trace_dirty)
            self.controls[spec.key] = widget
        else:
            if spec.optional:
                enable_var = tk.BooleanVar(value=False)
                self.enable_vars[spec.key] = enable_var
                ttk.Checkbutton(
                    ctrl,
                    text=spec.toggle_label,
                    variable=enable_var,
                    command=lambda s=spec: self._toggle_optional(s),
                ).pack(anchor="w")
            var = tk.StringVar()
            self.text_vars[spec.key] = var
            widget = self._make_input(ctrl, spec, var)
            widget.pack(fill="x", pady=(4 if spec.optional else 0, 0))
            var.trace_add("write", self._trace_dirty)
            self.controls[spec.key] = widget
        self._wrapped_label(ctrl, spec.help).pack(fill="x", pady=(4, 0))

    def _set_widget_state(self, spec: model.FieldSpec, enabled: bool) -> None:
        widget = self.controls[spec.key]
        if isinstance(widget, ttk.Combobox):
            widget.configure(state="readonly" if enabled else "disabled")
        else:
            widget.configure(state="normal" if enabled else "disabled")

    def _toggle_optional(self, spec: model.FieldSpec) -> None:
        enabled = bool(self.enable_vars[spec.key].get())
        self._set_widget_state(spec, enabled)
        if not self.loading:
            self.dirty = True
            self.status_var.set("有未保存的修改。")

    def _trace_dirty(self, *_args) -> None:
        if not self.loading:
            self.dirty = True
            self.status_var.set("有未保存的修改。")

    def _apply_loaded(self, loaded: model.LoadedConfig) -> None:
        self.loading = True
        try:
            for spec in model.FIELDS:
                key = spec.key
                if key not in VISIBLE_KEYS:
                    continue
                if spec.kind == "bool":
                    self.bool_vars[key].set(loaded.values[key] == "true")
                    continue
                value = loaded.values[key]
                if spec.kind == "enum":
                    label = self.enum_labels[key].get(value, value)
                    self.text_vars[key].set(label)
                else:
                    self.text_vars[key].set(value)
                if spec.optional:
                    is_present = bool(loaded.present.get(key))
                    self.enable_vars[key].set(is_present)
                    self._set_widget_state(spec, is_present)
        finally:
            self.loading = False
        self.loaded = loaded
        self.dirty = False

    def _load(self, initial: bool = False) -> bool:
        try:
            loaded = model.load_config_file(self.path)
        except model.ConfigError as exc:
            if initial:
                messagebox.showerror(
                    "无法打开配置",
                    f"{exc}\n\n为避免改坏文件，编辑器不会修改它。请先手动修复 {self.path}。",
                    parent=self.root,
                )
                self.root.destroy()
            else:
                messagebox.showerror("重新载入失败", str(exc), parent=self.root)
            return False
        self._apply_loaded(loaded)
        self.status_var.set("已载入。" if initial else "已重新载入。")
        return True

    def _reload(self) -> None:
        if self.dirty and not messagebox.askyesno(
            "有未保存的修改", "重新载入会丢掉还没保存的修改。继续吗？", parent=self.root
        ):
            return
        self._load()

    def _collect(self) -> tuple[dict[str, str], dict[str, bool]]:
        assert self.loaded is not None
        values = dict(self.loaded.values)
        enabled = {
            spec.key: bool(self.loaded.present.get(spec.key)) for spec in model.FIELDS
        }
        for key in VISIBLE_KEYS:
            spec = model.FIELD_BY_KEY[key]
            if spec.kind == "bool":
                values[key] = "true" if self.bool_vars[key].get() else "false"
                enabled[key] = True
                continue
            enabled[key] = bool(self.enable_vars[key].get()) if spec.optional else True
            raw = self.text_vars[key].get()
            if spec.kind == "enum":
                raw = self.enum_values[key].get(raw, raw)
            values[key] = raw
        return values, enabled

    def _save(self, _event=None) -> str:
        if self.loaded is None:
            return "break"
        values, enabled = self._collect()
        errors = model.validate_form(values, enabled)
        if errors:
            messagebox.showerror(
                "不能保存",
                "以下项目填写不正确，配置没有写入：\n\n"
                + "\n".join(f"• {error}" for error in errors),
                parent=self.root,
            )
            self.status_var.set("有错误，未保存。")
            return "break"
        try:
            new_loaded = model.save_config(self.loaded, values, enabled)
        except model.ConfigError as exc:
            messagebox.showerror("不能保存", str(exc), parent=self.root)
            self.status_var.set("保存失败，原文件没有改动。")
            return "break"
        except OSError as exc:
            messagebox.showerror(
                "保存失败", f"写文件时出错，原文件没有改动：\n{exc}", parent=self.root
            )
            self.status_var.set("保存失败，原文件没有改动。")
            return "break"
        self._apply_loaded(new_loaded)
        self.status_var.set(
            f"已保存（{datetime.now().strftime('%H:%M:%S')}），RM 终端下次启动生效。"
        )
        messagebox.showinfo(
            "已保存",
            f"配置已写入：\n{self.path}\n\nRM 终端下次启动时生效。",
            parent=self.root,
        )
        return "break"

    def _on_close(self) -> None:
        if self.dirty and not messagebox.askyesno(
            "有未保存的修改", "配置还没有保存，确定关闭吗？", parent=self.root
        ):
            return
        self.root.destroy()


def main(argv: list[str] | None = None) -> int:
    default_path = Path(__file__).resolve().parent.parent / "rm_terminal.conf"
    parser = argparse.ArgumentParser(description="RM Terminal 图形配置编辑器")
    parser.add_argument("--config", type=Path, default=default_path, help="配置文件路径")
    args = parser.parse_args(argv)
    root = tk.Tk()
    editor = ConfigEditor(root, args.config)
    if editor.loaded is not None:
        root.mainloop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
