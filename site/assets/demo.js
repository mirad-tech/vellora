/* Vellora 网页演示：小型 Markdown 渲染 + 所见即所得编辑 + 源码模式 + 搜索替换 + 侧栏 + 设置。
   全部在浏览器本地运行，不保存任何内容。 */
(function () {
  var app = document.getElementById('demo');
  if (!app) return;
  var $ = function (id) { return document.getElementById(id); };
  var doc = $('a-doc'), src = $('a-src'), scroller = $('a-scroll'), list = $('a-list');
  var findBox = $('a-find'), q = $('a-q'), r = $('a-r'), cnt = $('a-cnt');
  var menu = $('a-menu'), modal = $('a-modal'), toastEl = $('a-toast');

  var T = {
    zh: { open: '打开', mdDoc: 'Markdown 文档', doc: '文档', src: '源码', save: '保存', find: '搜索', side: '侧栏', settings: '设置',
      files: '文件', outline: '大纲', findPh: '查找', replPh: '替换为', repl: '替换', replAll: '全部替换',
      theme: '主题', sys: '系统', light: '浅色', dark: '深色', size: '字号', small: '小', mid: '中', large: '大',
      width: '阅读宽度', narrow: '窄', wide: '宽', unsavedBody: '切换前要保存修改吗？', discard: '不保存', saveSwitch: '保存并切换',
      unsaved: function (n) { return n + ' 有未保存的修改'; }, saved: '已保存（演示不会写入文件）',
      openTip: '网页演示打不开本地文件，下载后试试', folder: '我的笔记', none: '没有标题',
      replaced: function (n) { return '已替换 ' + n + ' 处'; } },
    en: { open: 'Open', mdDoc: 'Markdown document', doc: 'Doc', src: 'Source', save: 'Save', find: 'Find', side: 'Sidebar', settings: 'Settings',
      files: 'Files', outline: 'Outline', findPh: 'Find', replPh: 'Replace with', repl: 'Replace', replAll: 'All',
      theme: 'Theme', sys: 'System', light: 'Light', dark: 'Dark', size: 'Text size', small: 'S', mid: 'M', large: 'L',
      width: 'Reading width', narrow: 'Narrow', wide: 'Wide', unsavedBody: 'Save your changes before switching?', discard: "Don't save", saveSwitch: 'Save and switch',
      unsaved: function (n) { return n + ' has unsaved changes'; }, saved: 'Saved (the demo writes nothing)',
      openTip: "The web demo can't open local files. Download the app to try it.", folder: 'My notes', none: 'No headings',
      replaced: function (n) { return 'Replaced ' + n; } }
  };

  var DOCS = {
    zh: [
      { name: '欢迎.md', md: '# 欢迎使用 Vellora\n\n这是一个**可以直接编辑**的演示。点一下正文就能改字，就像在 Vellora 里一样；改完点顶栏的「源码」，看看它变成了什么 Markdown。\n\n## 试试这些\n\n- [x] 打开网页演示\n- [ ] 在正文里改几个字\n- [ ] 点「源码」切到源码模式\n- [ ] 按 `Ctrl+F` 搜索「Vellora」并替换\n- [ ] 用右上角的齿轮换成深色\n\n## 支持的格式\n\n| 格式 | 写法 |\n| --- | --- |\n| 粗体 | `**粗体**` |\n| 斜体 | `*斜体*` |\n| 行内代码 | `` `code` `` |\n| 链接 | `[文字](网址)` |\n\n> 安静地读，顺手地写。\n\n```js\nconsole.log("Hello, Vellora");\n```\n\n更多说明见 [GitHub](https://github.com/mirad-tech/vellora)。\n' },
      { name: '读书笔记.md', md: '# 读书笔记\n\n## 第一章\n\n中文正文默认首行缩进两个字，读起来更像一本书。Vellora 只排版看得到的部分，长文档也能顺畅滚动。\n\n## 第二章\n\n摘录：\n\n> 写作是思考的延伸。\n\n## 待读\n\n1. 《小王子》\n2. 《百年孤独》\n3. 《活着》\n' },
      { name: '更新日志.md', md: '# 更新日志\n\n## 0.2.13\n\n- 删空列表首项或末项后保存，不再多出 `&nbsp;`\n- 删掉有序列表第一项后，编号从原起始值接着排\n\n## 0.2.11 预览版\n\n- 新增 macOS 版（dmg，Apple 芯片与 Intel 通用）\n\n---\n\n完整记录见发布页。\n' }
    ],
    en: [
      { name: 'Welcome.md', md: '# Welcome to Vellora\n\nThis demo is **fully editable**. Click anywhere in the text and type, just like in Vellora. Then press **Source** in the top bar to see the Markdown behind it.\n\n## Try this\n\n- [x] Open the web demo\n- [ ] Change a few words in the text\n- [ ] Press Source to switch modes\n- [ ] Press `Ctrl+F`, find "Vellora" and replace it\n- [ ] Switch to dark with the gear icon\n\n## Supported formatting\n\n| Style | Markdown |\n| --- | --- |\n| Bold | `**bold**` |\n| Italic | `*italic*` |\n| Inline code | `` `code` `` |\n| Link | `[text](url)` |\n\n> Read quietly. Write freely.\n\n```js\nconsole.log("Hello, Vellora");\n```\n\nMore on [GitHub](https://github.com/mirad-tech/vellora).\n' },
      { name: 'Reading notes.md', md: '# Reading notes\n\n## Chapter one\n\nVellora only lays out what is on screen, so even very long documents scroll smoothly.\n\n## Chapter two\n\nA quote:\n\n> Writing is thinking on paper.\n\n## Up next\n\n1. The Little Prince\n2. One Hundred Years of Solitude\n3. To Live\n' },
      { name: 'Changelog.md', md: '# Changelog\n\n## 0.2.13\n\n- Emptying the first or last list item no longer saves a stray `&nbsp;`\n- Deleting the first item of an ordered list keeps its start number\n\n## 0.2.11 preview\n\n- New macOS build (dmg, Apple silicon and Intel)\n\n---\n\nFull notes on the releases page.\n' }
    ]
  };

  var lang = document.documentElement.lang === 'en' ? 'en' : 'zh';
  var files, cur = 0, mode = 'doc', tab = 'files', dirty = false, pending = -1;

  /* ---------- Markdown → HTML ---------- */
  function esc(s) { return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;'); }
  function inline(s) {
    var codes = [];
    s = s.replace(/``\s?(.+?)\s?``|`([^`]+)`/g, function (_, a, b) { codes.push(a || b); return '\u0000' + (codes.length - 1) + '\u0000'; });
    s = esc(s)
      .replace(/\[([^\]]+)\]\(([^)\s]+)\)/g, function (_, t, u) { return /^(https?:|mailto:|#)/.test(u) ? '<a href="' + u + '" target="_blank" rel="noopener">' + t + '</a>' : t; })
      .replace(/\*\*(.+?)\*\*/g, '<strong>$1</strong>')
      .replace(/(^|[^*])\*([^*\s][^*]*?)\*/g, '$1<em>$2</em>')
      .replace(/~~(.+?)~~/g, '<del>$1</del>');
    return s.replace(/\u0000(\d+)\u0000/g, function (_, i) { return '<code>' + esc(codes[i]) + '</code>'; });
  }
  function cells(line) { return line.trim().replace(/^\||\|$/g, '').split('|').map(function (c) { return c.trim(); }); }
  function render(md) {
    var L = md.replace(/\r/g, '').split('\n'), out = [], i = 0, m;
    while (i < L.length) {
      var l = L[i];
      if (!l.trim()) { i++; continue; }
      if ((m = l.match(/^```(\w*)/))) {
        var buf = []; i++;
        while (i < L.length && !/^```/.test(L[i])) buf.push(L[i++]);
        i++; out.push('<pre data-lang="' + esc(m[1]) + '"><code>' + esc(buf.join('\n')) + '</code></pre>'); continue;
      }
      if ((m = l.match(/^(#{1,3})\s+(.*)/))) { out.push('<h' + m[1].length + '>' + inline(m[2]) + '</h' + m[1].length + '>'); i++; continue; }
      if (/^(-{3,}|\*{3,})\s*$/.test(l)) { out.push('<hr>'); i++; continue; }
      if (/^>/.test(l)) {
        var qb = [];
        while (i < L.length && /^>/.test(L[i])) qb.push(L[i++].replace(/^>\s?/, ''));
        out.push('<blockquote><p>' + inline(qb.join(' ')) + '</p></blockquote>'); continue;
      }
      if (/^\|/.test(l) && i + 1 < L.length && /^\|?\s*:?-{3,}/.test(L[i + 1])) {
        var h = cells(l), rows = []; i += 2;
        while (i < L.length && /^\|/.test(L[i])) rows.push(cells(L[i++]));
        out.push('<table><thead><tr>' + h.map(function (c) { return '<th>' + inline(c) + '</th>'; }).join('') + '</tr></thead><tbody>' +
          rows.map(function (rw) { return '<tr>' + rw.map(function (c) { return '<td>' + inline(c) + '</td>'; }).join('') + '</tr>'; }).join('') + '</tbody></table>');
        continue;
      }
      if (/^\s*([-*]|\d+\.)\s+/.test(l)) {
        var ordered = /^\s*\d+\./.test(l), items = [];
        while (i < L.length && /^\s*([-*]|\d+\.)\s+/.test(L[i])) items.push(L[i++].replace(/^\s*([-*]|\d+\.)\s+/, ''));
        out.push((ordered ? '<ol>' : '<ul>') + items.map(function (it) {
          var t = it.match(/^\[( |x|X)\]\s+(.*)/);
          if (t) { var on = t[1] !== ' '; return '<li class="task' + (on ? ' done' : '') + '"><input type="checkbox" contenteditable="false"' + (on ? ' checked' : '') + '>' + inline(t[2]) + '</li>'; }
          return '<li>' + inline(it) + '</li>';
        }).join('') + (ordered ? '</ol>' : '</ul>'));
        continue;
      }
      var para = [];
      while (i < L.length && L[i].trim() && !/^(#{1,3}\s|```|>|\||\s*([-*]|\d+\.)\s+|-{3,}\s*$)/.test(L[i])) para.push(L[i++].trim());
      if (!para.length) para.push(L[i++].trim());
      out.push('<p>' + inline(para.join(' ')) + '</p>');
    }
    return out.join('');
  }

  /* ---------- HTML → Markdown（编辑后切到源码时用） ---------- */
  function mdInline(node) {
    var s = '';
    node.childNodes.forEach(function (n) {
      if (n.nodeType === 3) { s += n.nodeValue.replace(/\u00a0/g, ' '); return; }
      if (n.nodeType !== 1) return;
      var tag = n.tagName, inner = mdInline(n);
      if (tag === 'STRONG' || tag === 'B') s += inner.trim() ? '**' + inner + '**' : inner;
      else if (tag === 'EM' || tag === 'I') s += inner.trim() ? '*' + inner + '*' : inner;
      else if (tag === 'DEL' || tag === 'S') s += '~~' + inner + '~~';
      else if (tag === 'CODE') s += n.textContent.indexOf('`') >= 0 ? '`` ' + n.textContent + ' ``' : '`' + n.textContent + '`';
      else if (tag === 'A') s += '[' + inner + '](' + n.getAttribute('href') + ')';
      else if (tag === 'BR') s += ' ';
      else if (tag === 'INPUT') { }
      else s += inner;
    });
    return s;
  }
  function toMd(root) {
    var out = [];
    root.childNodes.forEach(function (n) {
      if (n.nodeType === 3) { if (n.nodeValue.trim()) out.push(n.nodeValue.trim()); return; }
      if (n.nodeType !== 1) return;
      var tag = n.tagName;
      if (/^H[1-6]$/.test(tag)) out.push('#'.repeat(Math.min(3, +tag[1])) + ' ' + mdInline(n).trim());
      else if (tag === 'UL' || tag === 'OL') {
        var k = 0, lines = [];
        n.querySelectorAll(':scope > li').forEach(function (li) {
          k++; var box = li.querySelector('input[type=checkbox]');
          var pre = tag === 'OL' ? k + '. ' : '- ';
          if (box) pre += box.checked ? '[x] ' : '[ ] ';
          lines.push(pre + mdInline(li).trim());
        });
        out.push(lines.join('\n'));
      } else if (tag === 'BLOCKQUOTE') out.push('> ' + mdInline(n).trim());
      else if (tag === 'PRE') out.push('```' + (n.getAttribute('data-lang') || '') + '\n' + n.textContent.replace(/\n$/, '') + '\n```');
      else if (tag === 'HR') out.push('---');
      else if (tag === 'TABLE') {
        var rows = [].slice.call(n.querySelectorAll('tr')).map(function (tr) {
          return '| ' + [].slice.call(tr.children).map(function (c) { return mdInline(c).trim().replace(/\|/g, '\\|'); }).join(' | ') + ' |';
        });
        if (rows.length) rows.splice(1, 0, '| ' + rows[0].split(' | ').map(function () { return '---'; }).join(' | ') + ' |');
        out.push(rows.join('\n'));
      } else {
        var t = mdInline(n).trim();
        if (t) out.push(t);
      }
    });
    return out.join('\n\n') + '\n';
  }

  /* ---------- 分段控件 ---------- */
  function seg(el, onPick) {
    var thumb = el.querySelector('.thumb'), btns = [].slice.call(el.querySelectorAll('button'));
    function select(b, animate) {
      btns.forEach(function (x) { x.setAttribute('aria-selected', x === b ? 'true' : 'false'); });
      if (!b.offsetWidth) return;
      if (!animate) thumb.style.transition = 'none';
      thumb.style.width = b.offsetWidth + 'px';
      thumb.style.transform = 'translateX(' + (b.offsetLeft - 3) + 'px)';
      if (!animate) { void thumb.offsetWidth; thumb.style.transition = ''; }
    }
    btns.forEach(function (b) { b.addEventListener('click', function () { select(b, true); onPick(b); }); });
    return {
      set: function (pred) { var b = btns.filter(pred)[0]; if (b) select(b, false); },
      relayout: function () { var b = el.querySelector('[aria-selected="true"]'); if (b) select(b, false); }
    };
  }
  var segMode = seg($('a-mode'), function (b) { setMode(b.dataset.mode); });
  var segTab = seg($('a-tab'), function (b) { tab = b.dataset.tab; renderList(); });
  var segTheme = seg($('a-theme'), function (b) { app.dataset.theme = b.dataset.v; });
  var segSize = seg($('a-size'), function (b) { app.style.setProperty('--a-fs', b.dataset.v); });
  var segWidth = seg($('a-width'), function (b) { app.style.setProperty('--a-w', b.dataset.v); });
  function relayoutAll() { [segMode, segTab, segTheme, segSize, segWidth].forEach(function (s) { s.relayout(); }); }

  /* ---------- 状态 ---------- */
  var toastTimer;
  function toast(msg) {
    toastEl.textContent = msg; toastEl.classList.add('on');
    clearTimeout(toastTimer); toastTimer = setTimeout(function () { toastEl.classList.remove('on'); }, 2200);
  }
  function setDirty(v) {
    dirty = v; app.classList.toggle('dirty', v);
    app.querySelector('[data-act="save"]').disabled = !v;
  }
  function currentMd() { clearMarks(); return mode === 'src' ? src.value : toMd(doc); }
  function load(i) {
    cur = i; doc.innerHTML = render(files[i].md); src.value = files[i].md;
    app.querySelector('.a-name').textContent = files[i].name;
    setDirty(false); scroller.scrollTop = 0; renderList();
    if (findBox.classList.contains('on')) runFind();
  }
  function save() { files[cur].md = currentMd(); setDirty(false); }
  function setMode(m) {
    if (m === mode) return;
    if (m === 'src') { src.value = currentMd(); } else { doc.innerHTML = render(src.value); }
    mode = m; app.classList.toggle('source', m === 'src');
    segMode.set(function (b) { return b.dataset.mode === m; });
    renderList();
    if (findBox.classList.contains('on')) runFind();
  }
  function applyText() {
    var t = T[lang];
    app.querySelectorAll('[data-t]').forEach(function (e) { var v = t[e.dataset.t]; if (typeof v === 'string') e.textContent = v; });
    app.querySelectorAll('[data-ph]').forEach(function (e) { e.placeholder = t[e.dataset.ph]; });
    app.querySelectorAll('[data-tip]').forEach(function (e) { e.title = t[e.dataset.tip]; e.setAttribute('aria-label', t[e.dataset.tip]); });
    doc.setAttribute('lang', lang);
  }
  function setLang(l) {
    lang = l === 'en' ? 'en' : 'zh';
    files = DOCS[lang].map(function (f) { return { name: f.name, md: f.md }; });
    applyText(); load(0);
    requestAnimationFrame(relayoutAll);
  }

  /* ---------- 侧栏 ---------- */
  var ico = {
    file: '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linejoin="round"><path d="M4 1.8h5.2L12.5 5v9.2H4z"/><path d="M9 2v3.3h3.3"/></svg>',
    folder: '<svg viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linejoin="round"><path d="M2 4h4l1.5 1.5H14v7H2z"/></svg>'
  };
  function renderList() {
    var t = T[lang], h = '';
    if (tab === 'files') {
      h += '<li class="a-folder">' + ico.folder.replace('<svg', '<svg style="width:12px;height:12px;vertical-align:-2px;margin-right:5px"') + esc(t.folder) + '</li>';
      files.forEach(function (f, i) { h += '<li><button data-file="' + i + '" class="' + (i === cur ? 'on' : '') + '">' + ico.file + esc(f.name) + '</button></li>'; });
    } else {
      var heads = mode === 'src'
        ? src.value.split('\n').filter(function (l) { return /^#{1,3}\s/.test(l); }).map(function (l) { var m = l.match(/^(#+)\s+(.*)/); return { lv: m[1].length, text: m[2].replace(/[*`]/g, '') }; })
        : [].slice.call(doc.querySelectorAll('h1,h2,h3')).map(function (e) { return { lv: +e.tagName[1], text: e.textContent }; });
      if (!heads.length) h = '<li class="a-folder">' + esc(t.none) + '</li>';
      heads.forEach(function (x, i) { h += '<li><button class="l' + x.lv + '" data-head="' + i + '">' + esc(x.text) + '</button></li>'; });
    }
    list.innerHTML = h;
  }
  list.addEventListener('click', function (e) {
    var b = e.target.closest('button'); if (!b) return;
    if (b.dataset.file != null) {
      var i = +b.dataset.file; if (i === cur) return;
      if (dirty) { pending = i; $('a-mt').textContent = T[lang].unsaved(files[cur].name); modal.classList.add('on'); return; }
      if (mode === 'src') setMode('doc');
      load(i);
    } else if (b.dataset.head != null) {
      if (mode === 'src') setMode('doc');
      var hs = doc.querySelectorAll('h1,h2,h3'), el = hs[+b.dataset.head];
      if (el) scroller.scrollTop = el.offsetTop - 16;
      list.querySelectorAll('button').forEach(function (x) { x.classList.toggle('on', x === b); });
      if (window.innerWidth <= 760) toggleSide(false);
    }
  });
  function toggleSide(v) {
    var on = v == null ? !app.classList.contains('side-open') : v;
    app.classList.toggle('side-open', on);
    app.querySelector('[data-act="side"]').setAttribute('aria-pressed', on);
    if (on) { renderList(); requestAnimationFrame(function () { segTab.relayout(); }); }
  }

  /* ---------- 搜索替换 ---------- */
  var marks = [], mi = -1, srcHits = [];
  function clearMarks() {
    doc.querySelectorAll('mark').forEach(function (m) { var p = m.parentNode; p.replaceChild(document.createTextNode(m.textContent), m); p.normalize(); });
    marks = [];
  }
  function runFind(keep) {
    var term = q.value, old = mi;
    clearMarks(); srcHits = []; mi = -1;
    if (!term) { cnt.textContent = ''; return; }
    var low = term.toLowerCase();
    if (mode === 'src') {
      var v = src.value.toLowerCase(), p = v.indexOf(low);
      while (p >= 0) { srcHits.push(p); p = v.indexOf(low, p + low.length); }
    } else {
      var walker = document.createTreeWalker(doc, NodeFilter.SHOW_TEXT, null), nodes = [], n;
      while ((n = walker.nextNode())) nodes.push(n);
      nodes.forEach(function (node) {
        var text = node.nodeValue, lt = text.toLowerCase(), idx = lt.indexOf(low);
        if (idx < 0) return;
        var frag = document.createDocumentFragment(), last = 0;
        while (idx >= 0) {
          frag.appendChild(document.createTextNode(text.slice(last, idx)));
          var mk = document.createElement('mark'); mk.textContent = text.slice(idx, idx + term.length);
          frag.appendChild(mk); marks.push(mk);
          last = idx + term.length; idx = lt.indexOf(low, last);
        }
        frag.appendChild(document.createTextNode(text.slice(last)));
        node.parentNode.replaceChild(frag, node);
      });
    }
    var total = mode === 'src' ? srcHits.length : marks.length;
    if (total) go(keep ? Math.min(Math.max(old, 0), total - 1) : 0, true); else cnt.textContent = '0/0';
  }
  function go(i, quiet) {
    var total = mode === 'src' ? srcHits.length : marks.length;
    if (!total) return;
    mi = (i + total) % total; cnt.textContent = (mi + 1) + '/' + total;
    if (mode === 'src') {
      if (!quiet) { src.focus(); src.setSelectionRange(srcHits[mi], srcHits[mi] + q.value.length); q.focus(); }
      var before = src.value.slice(0, srcHits[mi]).split('\n').length;
      src.scrollTop = Math.max(0, (before - 4) * 22.75);
    } else {
      marks.forEach(function (m, k) { m.classList.toggle('cur', k === mi); });
      var m = marks[mi], top = 0, e = m;
      while (e && e !== scroller) { top += e.offsetTop; e = e.offsetParent; }
      if (top < scroller.scrollTop + 40 || top > scroller.scrollTop + scroller.clientHeight - 60) scroller.scrollTop = top - scroller.clientHeight / 3;
    }
  }
  function replaceOne(all) {
    var term = q.value, rep = r.value;
    if (!term) return;
    var n = 0;
    if (mode === 'src') {
      if (!srcHits.length) return;
      var targets = all ? srcHits.slice().reverse() : [srcHits[mi]];
      targets.forEach(function (p) { src.value = src.value.slice(0, p) + rep + src.value.slice(p + term.length); n++; });
    } else {
      if (!marks.length) return;
      (all ? marks : [marks[mi]]).forEach(function (m) { m.textContent = rep; m.classList.add('done'); n++; });
      clearMarks();
    }
    setDirty(true); runFind(!all);
    if (all) toast(T[lang].replaced(n));
  }
  function openFind() {
    findBox.classList.add('on'); menu.classList.remove('on');
    var sel = window.getSelection && String(window.getSelection());
    if (sel && sel.length < 40 && app.contains(window.getSelection().anchorNode)) q.value = sel;
    q.focus(); q.select(); runFind();
  }
  function closeFind() { findBox.classList.remove('on'); clearMarks(); srcHits = []; }
  q.addEventListener('input', function () { runFind(); });
  q.addEventListener('keydown', function (e) {
    if (e.key === 'Enter') { e.preventDefault(); go(mi + (e.shiftKey ? -1 : 1)); }
    if (e.key === 'Escape') closeFind();
  });
  r.addEventListener('keydown', function (e) { if (e.key === 'Enter') { e.preventDefault(); replaceOne(false); } if (e.key === 'Escape') closeFind(); });

  /* ---------- 编辑 ---------- */
  try { document.execCommand('defaultParagraphSeparator', false, 'p'); } catch (e) { }
  var outlineTimer;
  doc.addEventListener('input', function () {
    if (marks.length) { clearMarks(); cnt.textContent = ''; }
    setDirty(true);
    clearTimeout(outlineTimer);
    outlineTimer = setTimeout(function () { if (tab === 'outline' && app.classList.contains('side-open')) renderList(); }, 300);
  });
  doc.addEventListener('change', function (e) {
    if (e.target.type === 'checkbox') { e.target.closest('li').classList.toggle('done', e.target.checked); setDirty(true); }
  });
  doc.addEventListener('click', function (e) {
    var a = e.target.closest('a');
    if (a && (e.ctrlKey || e.metaKey)) { e.preventDefault(); window.open(a.href, '_blank', 'noopener'); }
  });
  doc.addEventListener('paste', function (e) {
    e.preventDefault();
    var text = (e.clipboardData || window.clipboardData).getData('text/plain');
    document.execCommand('insertText', false, text);
  });
  src.addEventListener('input', function () { setDirty(true); srcHits = []; });
  src.addEventListener('keydown', function (e) {
    if (e.key === 'Tab') { e.preventDefault(); document.execCommand('insertText', false, '  '); }
  });

  /* ---------- 按钮与快捷键 ---------- */
  app.addEventListener('click', function (e) {
    var b = e.target.closest('[data-act]');
    if (!b) { if (!e.target.closest('.a-menu')) menu.classList.remove('on'); return; }
    var act = b.dataset.act;
    if (act !== 'menu') menu.classList.remove('on');
    switch (act) {
      case 'open': toast(T[lang].openTip); break;
      case 'save': save(); toast(T[lang].saved); break;
      case 'find': findBox.classList.contains('on') ? closeFind() : openFind(); break;
      case 'side': toggleSide(); break;
      case 'menu': menu.classList.toggle('on'); requestAnimationFrame(function () { segTheme.relayout(); segSize.relayout(); segWidth.relayout(); }); break;
      case 'prev': go(mi - 1); break;
      case 'next': go(mi + 1); break;
      case 'closefind': closeFind(); break;
      case 'repl': replaceOne(false); break;
      case 'replall': replaceOne(true); break;
      case 'discard': modal.classList.remove('on'); if (mode === 'src') { mode = 'doc'; app.classList.remove('source'); segMode.set(function (x) { return x.dataset.mode === 'doc'; }); } load(pending); break;
      case 'saveswitch': save(); modal.classList.remove('on'); if (mode === 'src') { mode = 'doc'; app.classList.remove('source'); segMode.set(function (x) { return x.dataset.mode === 'doc'; }); } load(pending); toast(T[lang].saved); break;
    }
  });
  app.addEventListener('keydown', function (e) {
    var mod = e.ctrlKey || e.metaKey;
    if (e.key === 'F6') { e.preventDefault(); setMode(mode === 'doc' ? 'src' : 'doc'); return; }
    if (!mod) { if (e.key === 'Escape') { menu.classList.remove('on'); modal.classList.remove('on'); } return; }
    var inDoc = mode === 'doc' && doc.contains(document.activeElement || null);
    if (inDoc && !e.shiftKey && !e.altKey && /^[bie]$/i.test(e.key)) {
      e.preventDefault();
      var kk = e.key.toLowerCase();
      if (kk === 'b') document.execCommand('bold');
      else if (kk === 'i') document.execCommand('italic');
      else {
        var sel = window.getSelection();
        if (sel.rangeCount && !sel.isCollapsed) {
          var rg = sel.getRangeAt(0), c = document.createElement('code');
          c.textContent = rg.toString(); rg.deleteContents(); rg.insertNode(c);
          sel.removeAllRanges(); var after = document.createRange(); after.setStartAfter(c); sel.addRange(after);
        }
      }
      setDirty(true); return;
    }
    var k = e.key.toLowerCase();
    if (k === 'f' || k === 'h') { e.preventDefault(); openFind(); }
    else if (k === 's') { e.preventDefault(); if (dirty) { save(); toast(T[lang].saved); } }
    else if (k === '\\') { e.preventDefault(); toggleSide(); }
    else if (k === ',') { e.preventDefault(); menu.classList.toggle('on'); requestAnimationFrame(relayoutAll); }
  });

  /* ---------- 启动 ---------- */
  segMode.set(function (b) { return b.dataset.mode === 'doc'; });
  segTab.set(function (b) { return b.dataset.tab === 'files'; });
  segTheme.set(function (b) { return b.dataset.v === 'auto'; });
  segSize.set(function (b) { return b.dataset.v === '15px'; });
  segWidth.set(function (b) { return b.dataset.v === '640px'; });
  setLang(lang);
  if (window.innerWidth > 980) toggleSide(true);
  document.addEventListener('mousedown', function (e) { if (!app.contains(e.target)) menu.classList.remove('on'); });
  document.addEventListener('vellora:lang', function (e) { setLang(e.detail); });
  addEventListener('resize', relayoutAll);
  if (document.fonts) document.fonts.ready.then(relayoutAll);
})();
