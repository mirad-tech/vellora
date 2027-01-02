"""Static release guards. No installer execution, registry writes or UI."""
from pathlib import Path
import json
import re
import unittest
import tomllib
R = Path(__file__).resolve().parents[2]
S = (R / 'installer/vellora-qt-preview.nsi').read_text(encoding='utf-8')
V = S.split('Function VerifyDestination\n', 1)[1].split('FunctionEnd', 1)[0]
PKG = (R / 'installer/package-qt.ps1').read_text(encoding='utf-8')
class ReleasePolicy(unittest.TestCase):
    def test_workspace_and_lock_versions(self):
        self.assertEqual(tomllib.loads((R/'Cargo.toml').read_text())['workspace']['package']['version'], '0.6.7')
        lock=tomllib.loads((R/'Cargo.lock').read_text())
        own=[p for p in lock['package'] if p['name'].startswith('vellora-')]
        self.assertEqual({p['name'] for p in own}, {'vellora-core','vellora-md','vellora-bridge'})
        self.assertTrue(all(p['version']=='0.6.7' for p in own))
    def test_website_matches_release_version(self):
        # The site deploys from main, so it must name the version being released.
        v=tomllib.loads((R/'Cargo.toml').read_text())['workspace']['package']['version']
        site=(R/'site/index.html').read_text(encoding='utf-8')
        self.assertEqual(re.findall(r'<meta name="vellora-version" content="([^"]*)"',site),[v])
        links=re.findall(r'releases/download/v(\d+\.\d+\.\d+)/Vellora-(?:Setup-)?(\d+\.\d+\.\d+)',site)
        self.assertTrue(links)
        self.assertEqual({x for pair in links for x in pair},{v})
        labels=re.findall(r'class="[^"]*\bver\b[^"]*">([^<]*)<',site)
        self.assertTrue(labels)
        self.assertEqual(set(labels),{v})
        docs=(R/'site/docs.html').read_text(encoding='utf-8')
        self.assertEqual(re.findall(r'<meta name="vellora-version" content="([^"]*)"',docs),[v])
        self.assertEqual(re.findall(r'<span class="upd"><span [^>]*>适用版本</span>\s*(\d+\.\d+\.\d+)\b',docs),[v])
    def test_download_page_fallback(self):
        # Offline, the download page shows checksums and the date only from a
        # fallback naming the release its links point to (or none at all,
        # between tools/bump_version.py and tools/update_site_fallback.py).
        v=tomllib.loads((R/'Cargo.toml').read_text())['workspace']['package']['version']
        js=(R/'site/downloads.js').read_text(encoding='utf-8')
        block=re.search(r'// BEGIN release fallback\n(.*?)  // END release fallback\n',js,re.S)
        self.assertIsNotNone(block)
        if block.group(1).strip()=='const fallback=null;':
            return
        self.assertEqual(re.findall(r"tag_name:'([^']*)'",block.group(1)),['v'+v])
        dates=re.findall(r"published_at:'([^']*)'",block.group(1))
        self.assertEqual(len(dates),1)
        self.assertRegex(dates[0],r'^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$')
        names=re.findall(r"\['([^']+)',\d+,'[0-9a-f]{64}'\]",block.group(1))
        self.assertTrue(names)
        self.assertTrue(all(v in n for n in names))
    def test_all_release_labels_agree(self):
        for f, needle in [('qt-app/vellora.pro','VERSION = 0.6.7'),('qt-app/src/main.cpp','setApplicationVersion(QStringLiteral("0.6.7"))'),('installer/package-qt.ps1',"$Version = '0.6.7'")]:
            self.assertIn(needle,(R/f).read_text(encoding='utf-8'))
        self.assertIn('!define APP_VERSION "0.6.7"',S)
        self.assertIn('VIAddVersionKey "ProductName" "Vellora"',S)
    def test_appstream_latest_release(self):
        from xml.etree import ElementTree
        version = tomllib.loads((R/'Cargo.toml').read_text())['workspace']['package']['version']
        metadata = ElementTree.parse(R/'installer/linux/io.github.mirad_tech.Vellora.metainfo.xml')
        latest = metadata.find('releases/release')
        self.assertIsNotNone(latest)
        self.assertEqual(latest.get('version'), version)
        self.assertEqual(latest.findtext("url[@type='details']"),
                         f'https://github.com/mirad-tech/vellora/releases/tag/v{version}')
    def test_explicit_upgrade_allowlist_with_registered_directory(self):
        branch=V.split('!if "${APP_VERSION}" == "0.6.7"',1)[1].split('!endif',1)[0]
        self.assertEqual(re.findall(r'\$0 == "([0-9.]+)"',branch), ['0.1.0','0.1.1','0.1.2','0.1.3','0.1.4','0.1.5','0.1.6','0.1.7','0.1.8','0.2.0','0.2.1','0.2.2','0.2.3','0.2.4','0.2.5','0.2.6','0.2.7','0.2.8','0.2.9','0.2.10','0.2.11','0.2.12','0.2.13','0.3.0','0.3.1','0.4.0','0.4.1','0.4.2','0.5.0','0.5.1','0.5.2','0.6.0','0.6.1','0.6.2'])
        self.assertIn('${If} $2 == $INSTDIR\n        StrCpy $3 1\n      ${EndIf}',branch)
        self.assertIn('ReadRegStr $2 HKCU "${INSTALL_KEY}" "InstallDir"',branch)
    def test_marker_version_and_foreign_directory_guards(self):
        self.assertLess(V.index('$0 == "${INSTALLER_ID}"'),V.index('StrCpy $3 0'))
        self.assertIn('${If} $0 == "${APP_VERSION}"\n      StrCpy $3 1',V)
        reject=V.split('${If} $3 != 1',1)[1].split('${EndIf}',1)[0]
        self.assertIn('SetErrorLevel 2',reject);self.assertIn('Abort',reject)
        self.assertIn('${AndIf} $0 != $INSTDIR',V)
        self.assertIn('FindFirst $0 $1 "$INSTDIR\\*.*"',V)
        self.assertIn('Call VerifyDestination',S.split('Section "Vellora"',1)[1])
    def test_non_destructive_defaults(self):
        self.assertIn('RequestExecutionLevel user',S)
        self.assertIn('StrCpy $AssociationSelected ${BST_UNCHECKED}',S)
        self.assertIn('!include "${UNINSTALL_LIST}"',S)
        self.assertNotRegex(S,r'(?im)^\s*RMDir\s+/r\s+"\$INSTDIR"')
        self.assertNotRegex(S,r'(?im)^\s*Delete\s+"\$INSTDIR\\\*')
    def test_files_of_earlier_packages_are_removed_by_name(self):
        macro=S.split('!macro VELLORA_REMOVE_LEGACY_FILES',1)[1].split('!macroend',1)[0]
        for version in ('6.8.3','6.12.1'):
            for module in ('qtbase','qtsvg','qtimageformats'):
                self.assertIn('Delete "$INSTDIR\\licenses\\qt-sbom\\%s-%s.spdx.json"'%(module,version),macro)
        self.assertNotIn('*',macro)
        self.assertNotIn('/r',macro)
        uninstall=S.split('Section "Uninstall"',1)[1]
        self.assertLess(uninstall.index('!insertmacro VELLORA_REMOVE_LEGACY_FILES'),uninstall.index('!include "${UNINSTALL_LIST}"'))
        self.assertIn('!insertmacro VELLORA_REMOVE_LEGACY_FILES',S.split('Section "Vellora"',1)[1].split('SectionEnd',1)[0])
        self.assertIn('${If} $INSTDIR == "$LOCALAPPDATA\\Programs\\Vellora"',V)
        self.assertIn('"$module.spdx.json"',PKG)
    def test_uninstall_leaves_no_empty_vellora_key(self):
        un=S.split('Function un.RemoveOwnedMarkdownAssociations',1)[1].split('FunctionEnd',1)[0]
        self.assertIn('DeleteRegKey /ifempty HKCU "Software\\Vellora"',un)
        self.assertLess(un.index('DeleteRegKey HKCU "${ASSOC_CAPABILITIES}"'),un.index('DeleteRegKey /ifempty HKCU "Software\\Vellora"'))
    def test_license_page_names_its_own_button(self):
        self.assertLess(S.index('!define MUI_LICENSEPAGE_TEXT_BOTTOM "$(LicenseBottom)"'),S.index('!insertmacro MUI_PAGE_LICENSE'))
        self.assertIn('“我接受”',S)
    def test_portable_marker_only_in_the_zip(self):
        # The setup and its uninstall list come from $portable: the marker must
        # only reach a separate copy, after NSIS, or installs would turn portable.
        files=PKG.index('$entries = Get-ChildItem -LiteralPath $portable -Recurse -File')
        nsis=PKG.index('& $MakeNsis')
        marker=PKG.index("'assets\\portable.txt'")
        self.assertLess(files,nsis);self.assertLess(nsis,marker)
        self.assertEqual(len(re.findall(r'Copy-Item[^\n]*portable\.txt',PKG)),1)
        self.assertIn(') -Destination $zipRoot',PKG[marker:marker+60])
        self.assertLess(PKG.index("throw 'The installer source must not contain portable.txt.'"),marker)
        self.assertIn('portable_zip_sha256=',PKG)
        self.assertTrue((R/'installer/assets/portable.txt').is_file())
        note=(R/'installer/assets/README-dist.txt').read_text(encoding='utf-8-sig')
        self.assertIn('{VERSION}',note);self.assertIn('portable.txt',note)
class WindowsArchitectures(unittest.TestCase):
    """x64 and ARM64 Windows packages: their own names, processor guards and update files."""
    REL=(R/'.github/workflows/release.yml').read_text(encoding='utf-8')
    def test_setup_names_and_default_arch(self):
        self.assertIn('!ifndef APP_ARCH\n  !define APP_ARCH "x64"\n!endif',S)
        self.assertIn('!if "${APP_ARCH}" == "arm64"\nOutFile "${OUT_DIR}\\Vellora-Setup-${APP_VERSION}-arm64.exe"\n!else\nOutFile "${OUT_DIR}\\Vellora-Setup-${APP_VERSION}.exe"\n!endif',S)
        self.assertIn('"/DAPP_ARCH=$arch"',PKG)
        self.assertIn('"Vellora-Setup-$Version-arm64.exe"',PKG)
        self.assertIn('"Vellora-$Version-portable-$arch.zip"',PKG)
        self.assertIn("-query QMAKE_XSPEC",PKG)
        self.assertIn('0xAA64',PKG)
    def test_processor_guards(self):
        init=S.split('Function .onInit\n',1)[1].split('FunctionEnd',1)[0]
        arm=init.split('!if "${APP_ARCH}" == "arm64"',1)[1].split('!else',1)[0]
        self.assertIn('${IfNot} ${IsNativeARM64}',arm);self.assertIn('SetErrorLevel 2',arm);self.assertIn('Abort',arm)
        x64=init.split('!else',1)[1].split('!endif',1)[0]
        self.assertIn('/SD IDYES IDYES',x64)
        self.assertIn('!include "x64.nsh"',S)
        self.assertIn('WriteINIStr "$INSTDIR\\vellora-install.ini" "Vellora" "Arch" "${APP_ARCH}"',S)
        guard=V.split('ReadINIStr $5 "$INSTDIR\\vellora-install.ini" "Vellora" "Arch"',1)[1]
        self.assertIn('${If} $5 == ""\n      StrCpy $5 "x64"',guard)
        self.assertIn('${If} $5 != "${APP_ARCH}"\n    ${AndIf} $UpdateMode != 1',guard)
    def test_release_requires_and_builds_arm64(self):
        self.assertIn('test -f "Vellora-Setup-$VERSION-arm64.exe"',self.REL)
        self.assertIn('test -f "Vellora-$VERSION-portable-arm64.zip"',self.REL)
        job=self.REL.split('\n  windows-arm64:\n',1)[1].split('\n  linux:\n',1)[0]
        self.assertIn('runs-on: windows-11-arm',job)
        self.assertIn('win64_msvc2022_arm64',job)
        # The manual path only builds an artifact: no release writes, no token use.
        self.assertNotIn('gh release',job);self.assertNotIn('contents: write',job)
        draft=self.REL.split('\n  draft:\n',1)[1]
        self.assertIn('needs: [version, windows, windows-arm64, ',draft)
        self.assertIn("if: github.event_name == 'push'",draft)
    def test_site_and_updater_pick_the_x64_setup_by_exact_name(self):
        site=(R/'site/index.html').read_text(encoding='utf-8')
        self.assertIn('data-asset="^Vellora-Setup-\\d+\\.\\d+\\.\\d+\\.exe$"',site)
        upd=(R/'qt-app/src/app_update.cpp').read_text(encoding='utf-8')
        self.assertIn('"Vellora-Setup-%1-arm64.exe"',upd)
        self.assertIn('QSysInfo::buildCpuArchitecture()',upd)
class InstallerLanguages(unittest.TestCase):
    """Chinese Windows display languages get the Chinese setup, all others English."""
    def test_english_default_and_chinese_by_display_language(self):
        langs=re.findall(r'!insertmacro MUI_LANGUAGE "(\w+)"',S)
        self.assertEqual(langs,['English','SimpChinese'])
        self.assertNotIn('MUI_LANGDLL',S)
        pick=S.split('!macro VELLORA_PICK_LANGUAGE',1)[1].split('!macroend',1)[0]
        self.assertIn('GetUserDefaultUILanguage',pick)
        self.assertIn('IntOp $0 $0 & 0x3FF',pick)
        self.assertIn('${If} $0 = 0x04\n    StrCpy $LANGUAGE ${LANG_SIMPCHINESE}',pick)
        self.assertIn('StrCpy $LANGUAGE ${LANG_ENGLISH}',pick)
        for init in ('Function .onInit\n','Function un.onInit\n'):
            body=S.split(init,1)[1].split('FunctionEnd',1)[0]
            self.assertTrue(body.lstrip().startswith('!insertmacro VELLORA_PICK_LANGUAGE'),init)
    def test_every_message_has_both_languages(self):
        defined={}
        for name,lang in re.findall(r'^LangString (\w+) \$\{LANG_(\w+)\} ',S,re.M):
            defined.setdefault(name,set()).add(lang)
        self.assertTrue(defined)
        for name,langs in defined.items():
            self.assertEqual(langs,{'ENGLISH','SIMPCHINESE'},name)
        used=set(re.findall(r'\$\((\w+)\)',S))
        self.assertEqual(used,set(defined))
        for line in S.splitlines():
            if line.lstrip().startswith((';','LangString','!define UNINSTALL_LINK_')): continue
            self.assertNotRegex(line,r'[\u4e00-\u9fff]',line)
    def test_both_uninstall_shortcut_names_are_guarded_and_removed(self):
        for name in ('${UNINSTALL_LINK_ZH}','${UNINSTALL_LINK_EN}'):
            self.assertIn('${OrIf} ${FileExists} "$SMPROGRAMS\\Vellora\\'+name+'"',V)
            uninstall=S.split('Section "Uninstall"',1)[1]
            self.assertIn('Delete "$SMPROGRAMS\\Vellora\\'+name+'"',uninstall)
        self.assertIn('!define UNINSTALL_LINK_ZH "卸载 Vellora.lnk"',S)
class WhatsNewNotes(unittest.TestCase):
    """qt-app/whats-new/<version>.json: one release's notes in both languages, compiled in via resources.qrc."""
    DIR=R/'qt-app/whats-new'
    def files(self):
        files=sorted(self.DIR.glob('*.json'))
        self.assertTrue(files)
        return files
    def test_every_file_is_complete_in_both_languages(self):
        for f in self.files():
            with self.subTest(f.name):
                self.assertRegex(f.stem,r'^\d+\.\d+\.\d+$')
                notes=json.loads(f.read_text(encoding='utf-8'))
                self.assertIsInstance(notes,dict)
                self.assertEqual(set(notes),{'zh','en'})
                counts=set()
                for lang in ('zh','en'):
                    part=notes[lang]
                    self.assertLessEqual(set(part),{'title','items','extra'},lang)
                    self.assertTrue(isinstance(part.get('title'),str) and part['title'].strip(),lang)
                    if 'extra' in part:
                        self.assertTrue(isinstance(part['extra'],str) and part['extra'].strip(),lang)
                    items=part.get('items')
                    self.assertTrue(isinstance(items,list) and items,lang)
                    for item in items:
                        self.assertEqual(set(item),{'title','description'},lang)
                        self.assertTrue(all(isinstance(v,str) and v.strip() for v in item.values()),lang)
                    counts.add(len(items))
                self.assertEqual(len(counts),1,'zh and en list a different number of items')
                self.assertEqual('extra' in notes['zh'],'extra' in notes['en'])
                self.assertNotRegex(json.dumps(notes['en'],ensure_ascii=False),r'[\u4e00-\u9fff]')
    def test_every_file_is_in_the_qrc(self):
        qrc=(R/'qt-app/resources.qrc').read_text(encoding='utf-8')
        listed=re.findall(r'<file>whats-new/([^<]+)</file>',qrc)
        self.assertEqual(sorted(listed),[f.name for f in self.files()])
        self.assertIn('<qresource prefix="/vellora">',qrc)
if __name__=='__main__': unittest.main(verbosity=2)
