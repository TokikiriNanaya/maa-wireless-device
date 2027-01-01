#!/usr/bin/env python3
"""Apply the minimal MaaWpfGui patch that exposes TouchMode "MaaFw" to MaaWirelessDevice.

Usage: python scripts/apply_gui_patch.py <path-to-MaaAssistantArknights-checkout> [--control-unit NAME]

Byte-level anchor replacement: preserves each file's BOM and CRLF/LF endings,
and asserts every anchor occurs exactly once (fails loudly if upstream GUI
refactors a target file).
"""
import argparse
import os


def apply_block(root, rel, replacements):
    path = os.path.join(root, rel.replace("/", os.sep))
    with open(path, "rb") as f:
        data = f.read()
    nl = b"\r\n" if b"\r\n" in data else b"\n"
    for old, new in replacements:
        old_b = old.replace("\n", nl.decode()).encode("utf-8")
        new_b = new.replace("\n", nl.decode()).encode("utf-8")
        count = data.count(old_b)
        if count != 1:
            raise SystemExit(
                f"ERROR in {rel}: anchor found {count} times (expected 1):\n{old}"
            )
        data = data.replace(old_b, new_b, 1)
    with open(path, "wb") as f:
        f.write(data)
    print(f"patched {rel} ({len(replacements)} block(s))")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("root", help="Path to MaaAssistantArknights checkout")
    ap.add_argument("--control-unit", default="MaaLinuxControlUnit", help="Extras.control_unit library name")
    args = ap.parse_args()
    root = args.root
    if not os.path.isdir(root):
        raise SystemExit(f"Checkout directory not found: {root}")
    cu = args.control_unit
    if not cu.replace("_", "").isalnum():
        raise SystemExit(f"Invalid control_unit library name: {cu}")

    apply_block(
        root,
        "src/MaaWpfGui/Constants/Enums/TouchMode.cs",
        [
            (
                "    WsaExtras = 6,\n}",
                "    WsaExtras = 6,\n\n"
                "    /// <summary>\n"
                "    /// MaaFw 通用控制单元插件模式（MaaWirelessDevice 用于挂载无线真机 DroidCast 截图 + root minitouch 触控）。\n"
                "    /// GUI-local value; Core receives the string \"MaaFw\" (Core TouchMode.MaaFw = 8).\n"
                "    /// </summary>\n"
                "    MaaFw = 7,\n}",
            )
        ],
    )

    apply_block(
        root,
        "src/MaaWpfGui/Extensions/TouchModeExtensions.cs",
        [
            (
                '            TouchMode.WsaExtras => "WsaExtras",\n',
                '            TouchMode.WsaExtras => "WsaExtras",\n'
                '            TouchMode.MaaFw => "MaaFw",\n',
            )
        ],
    )

    apply_block(
        root,
        "src/MaaWpfGui/ViewModels/UserControl/Settings/ConnectSettingsUserControlModel.cs",
        [
            (
                '        (TouchMode.WsaExtras, "Connection.TouchMode.WsaExtras"));',
                '        (TouchMode.WsaExtras, "Connection.TouchMode.WsaExtras"),\n'
                '        (TouchMode.MaaFw, "Connection.TouchMode.MaaFw"));',
            )
        ],
    )

    apply_block(
        root,
        "src/MaaWpfGui/Main/AsstProxy.cs",
        [
            (
                "    private void ApplyConnectionExtras()\n    {\n",
                "    private void ApplyConnectionExtras()\n    {\n"
                "        if (SettingsViewModel.ConnectSettings.TouchMode == TouchMode.MaaFw)\n"
                "        {\n"
                "            var customExtras = new JObject {\n"
                f'                ["control_unit"] = "{cu}",\n'
                '                ["target_is_pc"] = false,\n'
                '                ["screen_resolution"] = new JObject { ["width"] = 1280, ["height"] = 720 },\n'
                '                ["adb"] = SettingsViewModel.ConnectSettings.AdbPath,\n'
                '                ["address"] = SettingsViewModel.ConnectSettings.ConnectAddress,\n'
                "            };\n"
                '            AsstSetConnectionExtras("MaaFw", JsonConvert.SerializeObject(customExtras));\n'
                "        }\n",
            )
        ],
    )

    locale_strings = {
        "zh-cn": "MaaFw（MaaWirelessDevice 无线真机）",
        "zh-tw": "MaaFw（MaaWirelessDevice 無線實機）",
        "en-us": "MaaFw (MaaWirelessDevice)",
        "ja-jp": "MaaFw (MaaWirelessDevice)",
        "ko-kr": "MaaFw (MaaWirelessDevice)",
    }
    for lang, text in locale_strings.items():
        rel = f"src/MaaWpfGui/Res/Localizations/{lang}.xaml"
        apply_block(
            root,
            rel,
            [
                (
                    '    <system:String x:Key="Connection.TouchMode.MaaTouch">',
                    f'    <system:String x:Key="Connection.TouchMode.MaaFw">{text}</system:String>\n'
                    '    <system:String x:Key="Connection.TouchMode.MaaTouch">',
                )
            ],
        )

    print("All GUI patches applied successfully.")


if __name__ == "__main__":
    main()
