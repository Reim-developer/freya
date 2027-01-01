#!/usr/bin/env python3
"""Static checks for the Windows MSI authoring.

The interactive wizard and the dual-scope install behavior
are exercised on Windows by packaging/windows/smoke-msi.ps1.
This test pins the authoring those behaviors depend on, so a
regression to a scope-less, UI-less, or PATH-less package
fails on every platform: dual scope with a per-user default,
the stock scope and folder dialogs, the custom PATH options
dialog, per-scope PATH components, the license page, and
the both-scope smoke script cases.
"""

import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path.cwd()
WXS = ROOT / "packaging" / "windows" / "freya.wxs"
SMOKE = ROOT / "packaging" / "windows" / "smoke-msi.ps1"
LICENSE_RTF = ROOT / "packaging" / "windows" / "LICENSE.rtf"

NS = {"w": "http://wixtoolset.org/schemas/v4/wxs",
      "ui": "http://wixtoolset.org/schemas/v4/wxs/ui"}

failures = []


def check(condition, message):
    if condition:
        print(f"ok: {message}")
    else:
        failures.append(message)
        print(f"FAIL: {message}")


def find_all(root, path):
    return root.findall(path, NS)


def main():
    check(WXS.is_file(), "packaging/windows/freya.wxs exists")
    check(SMOKE.is_file(), "packaging/windows/smoke-msi.ps1 exists")
    check(LICENSE_RTF.is_file(), "packaging/windows/LICENSE.rtf exists")
    if failures:
        return 1

    tree = ET.parse(WXS)
    root = tree.getroot()
    text = WXS.read_text(encoding="utf-8")

    package = root.find(".//w:Package", NS)
    check(package is not None, "Package element present")
    check(package.get("Scope") == "perUserOrMachine",
          "package is dual-scope (Scope=perUserOrMachine)")
    check(package.find("w:MajorUpgrade", NS) is not None,
          "MajorUpgrade preserved")

    properties = {p.get("Id"): p.get("Value")
                  for p in find_all(root, ".//w:Property")}
    check(properties.get("FREYA_ADDTOPATH") == "1",
          "FREYA_ADDTOPATH defaults to 1")
    check(properties.get("DISABLEROLLBACK") == "1",
          "rollback disabled so Windows Installer never "
          "creates Config.Msi rollback files on the target "
          "volume (error 1926 on secondary drives)")
    check(properties.get("WixAppFolder") == "WixPerUserFolder",
          "scope dialog defaults to per-user")
    check("installed successfully" in
          properties.get("WIXUI_EXITDIALOGOPTIONALTEXT", ""),
          "finish dialog states success")

    variables = {v.get("Id"): v.get("Value")
                 for v in find_all(root, ".//w:WixVariable")}
    check(variables.get("WixUISupportPerUser") == "1",
          "WixUISupportPerUser enabled")
    check(variables.get("WixUISupportPerMachine") == "1",
          "WixUISupportPerMachine enabled")
    check("LICENSE.rtf" in variables.get("WixUILicenseRtf", ""),
          "license page uses the shipped LICENSE.rtf")
    check("Apache License" in LICENSE_RTF.read_text(encoding="utf-8"),
          "LICENSE.rtf carries the Apache license text")

    wix_ui = root.find(".//ui:WixUI", NS)
    check(wix_ui is not None and wix_ui.get("Id") == "WixUI_InstallDir",
          "WixUI_InstallDir dialog set referenced")
    check(wix_ui is not None and
          wix_ui.get("InstallDirectory") == "INSTALLFOLDER",
          "folder dialog edits INSTALLFOLDER")

    publishes = find_all(root, ".//w:Publish")

    def has_publish(dialog, control, event=None, value=None,
                    prop=None, order=None):
        for pub in publishes:
            if pub.get("Dialog") != dialog or pub.get("Control") != control:
                continue
            if event is not None and pub.get("Event") != event:
                continue
            if value is not None and pub.get("Value") != value:
                continue
            if prop is not None and pub.get("Property") != prop:
                continue
            if order is not None and pub.get("Order") != order:
                continue
            return True
        return False

    check(has_publish("LicenseAgreementDlg", "Next", "NewDialog",
                      "InstallScopeDlg"),
          "license page leads to the scope dialog")
    check(has_publish("InstallScopeDlg", "Next", "NewDialog",
                      "InstallDirDlg"),
          "scope dialog leads to the folder dialog")
    check(has_publish("InstallScopeDlg", "Next", prop="ALLUSERS",
                      value="1"),
          "scope dialog can select all-users (ALLUSERS=1)")
    check(has_publish("InstallScopeDlg", "Next",
                      prop="MSIINSTALLPERUSER", value="1"),
          "scope dialog can select per-user (MSIINSTALLPERUSER=1)")
    check(has_publish("InstallScopeDlg", "Next", prop="INSTALLFOLDER",
                      value="[LocalAppDataFolder]Programs\\Freya"),
          "per-user default folder is LocalAppData Programs Freya")
    check(has_publish("InstallScopeDlg", "Next", prop="INSTALLFOLDER",
                      value="[%ProgramFiles]\\Freya"),
          "all-users default folder is Program Files Freya")
    check(has_publish("InstallScopeDlg", "Next", "DoAction",
                      "FindRelatedProducts"),
          "scope choice re-runs FindRelatedProducts")
    check(has_publish("InstallDirDlg", "Next", "NewDialog",
                      "FreyaOptionsDlg"),
          "folder dialog leads to the options dialog")
    check(has_publish("VerifyReadyDlg", "Back", "NewDialog",
                      "FreyaOptionsDlg"),
          "ready dialog goes back to the options dialog")

    dialog = None
    for candidate in find_all(root, ".//w:Dialog"):
        if candidate.get("Id") == "FreyaOptionsDlg":
            dialog = candidate
    check(dialog is not None, "custom FreyaOptionsDlg present")
    if dialog is not None:
        controls = {c.get("Id"): c
                    for c in dialog.findall("w:Control", NS)}
        checkbox = controls.get("AddToPath")
        check(checkbox is not None and
              checkbox.get("Type") == "CheckBox" and
              checkbox.get("Property") == "FREYA_ADDTOPATH",
              "options dialog has the PATH checkbox")
        check("Folder" in controls and
              "[INSTALLFOLDER]" in controls["Folder"].get("Text", ""),
              "options dialog shows the install folder")

    components = {c.get("Id"): c
                  for c in find_all(root, ".//w:Component")}
    for comp_id, system, condition in (
            ("PathEnvironmentMachine", "yes", "ALLUSERS = 1"),
            ("PathEnvironmentUser", "no", "NOT (ALLUSERS = 1)")):
        comp = components.get(comp_id)
        check(comp is not None, f"{comp_id} component present")
        if comp is None:
            continue
        check(condition in comp.get("Condition", "") and
              "FREYA_ADDTOPATH = 1" in comp.get("Condition", ""),
              f"{comp_id} conditioned on scope and FREYA_ADDTOPATH")
        env = comp.find("w:Environment", NS)
        check(env is not None and env.get("Name") == "PATH" and
              env.get("System") == system and
              env.get("Permanent") == "no" and
              env.get("Value") == "[INSTALLFOLDER]",
              f"{comp_id} writes the matching PATH, removed on uninstall")
        registry = comp.find("w:RegistryValue", NS)
        check(registry is not None and registry.get("Root") == "HKMU" and
              registry.get("KeyPath") == "yes",
              f"{comp_id} keyed on an HKMU registry value")

    directory = None
    for candidate in find_all(root, ".//w:Directory"):
        if candidate.get("Id") == "INSTALLFOLDER":
            directory = candidate
    check(directory is not None and directory.get("Name") == "Freya",
          "INSTALLFOLDER directory named Freya")
    check("ProgramFiles64Folder" in text,
          "INSTALLFOLDER rooted at ProgramFiles64Folder "
          "(redirected to LocalAppData Programs per-user)")

    check("FreyaRuntimeDll" in components,
          "libfreya.dll component present")
    check("libfreya.dll" in text,
          "MSI bundles libfreya.dll beside freya.exe")

    lsp_component = components.get("FreyaLspExe")
    check(lsp_component is not None,
          "freya-lsp.exe component present")
    if lsp_component is not None:
        lsp_file = lsp_component.find("w:File", NS)
        check(lsp_file is not None and
              lsp_file.get("Source", "").endswith(
                  r"bin\freya-lsp.exe"),
              "freya-lsp.exe component installs bin/freya-lsp.exe")
    feature_refs = {ref.get("Id")
                    for ref in find_all(root, ".//w:ComponentRef")}
    check("FreyaLspExe" in feature_refs,
          "main feature references the freya-lsp.exe component")

    smoke = SMOKE.read_text(encoding="utf-8")
    for needle, message in (
            ("WixToolset.UI.wixext/5.0.2",
             "smoke script pins the UI extension"),
            ("-ext WixToolset.UI.wixext",
             "smoke script builds with the UI extension"),
            ("per-user-custom-path-off", "smoke covers per-user custom"),
            ("per-user-default-path-on", "smoke covers per-user default"),
            ("all-users-custom-path-on", "smoke covers all-users custom"),
            ("all-users-default-path-off",
             "smoke covers all-users default"),
            ("FREYA_ADDTOPATH=0", "smoke covers PATH off"),
            ("FREYA_ADDTOPATH=1", "smoke covers PATH on"),
            ("MSIINSTALLPERUSER=1", "smoke covers explicit per-user"),
            ("ALLUSERS=1", "smoke covers explicit all-users"),
            ("--version", "smoke runs freya --version"),
            ("hello", "smoke runs the hello example"),
            ("FROM std IMPORT strings", "smoke runs a std import"),
            ("FREYA_STD", "smoke controls FREYA_STD"),
            ("'unset'", "smoke covers FREYA_STD unset"),
            ("'empty'", "smoke covers FREYA_STD empty"),
            ("'new', 'app'", "smoke scaffolds a project"),
            ("'build'", "smoke builds the scaffolded project"),
            ("libfreya.dll",
             "smoke asserts the bundled DLL"),
            ("freya-lsp.exe",
             "smoke asserts the installed language server"),
            ("RollbackDisabled",
             "smoke asserts rollback is disabled in the "
             "msiexec log"),
            ("Config.Msi",
             "smoke asserts no Config.Msi rollback path "
             "appears in the msiexec log")):
        check(needle in smoke, message)

    if failures:
        print(f"\n{len(failures)} windows installer check(s) failed")
        return 1
    print("\nwindows installer checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
