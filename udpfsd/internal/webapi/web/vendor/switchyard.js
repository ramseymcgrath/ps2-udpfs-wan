/* @ds-bundle: {"format":4,"namespace":"Switchyard","components":[{"name":"AppShell"},{"name":"Sidebar"},{"name":"TopBar"},{"name":"PageHeader"},{"name":"Button"},{"name":"IconButton"},{"name":"Icon"},{"name":"Kbd"},{"name":"Badge"},{"name":"Field"},{"name":"Input"},{"name":"Select"},{"name":"Switch"},{"name":"CopyField"},{"name":"Tabs"},{"name":"Card"},{"name":"StatCard"},{"name":"DataTable"},{"name":"SettingsRow"},{"name":"LogViewer"},{"name":"EmptyState"},{"name":"Toast"}]} */
(function () {
  "use strict";
  var React = window.React;
  var h = React.createElement;
  var useState = React.useState;
  var useEffect = React.useEffect;
  var useRef = React.useRef;
  var useMemo = React.useMemo;
  var useCallback = React.useCallback;
  var useId = React.useId || function () { var r = useRef(null); if (r.current === null) r.current = "sy-" + Math.random().toString(36).slice(2, 9); return r.current; };

  function cx() {
    var out = [];
    for (var i = 0; i < arguments.length; i++) if (arguments[i]) out.push(arguments[i]);
    return out.join(" ");
  }
  function omit(obj, keys) {
    var o = {};
    for (var k in obj) if (Object.prototype.hasOwnProperty.call(obj, k) && keys.indexOf(k) === -1) o[k] = obj[k];
    return o;
  }

  /* ---------- Icon ---------- */
  function ring(cx0, cy0, r) {
    return "M" + (cx0 - r) + " " + cy0 + "a" + r + " " + r + " 0 1 0 " + 2 * r + " 0a" + r + " " + r + " 0 1 0 " + -2 * r + " 0";
  }
  var ICONS = {
    home: ["M4 11l8-7 8 7v9h-5v-6H9v6H4z"],
    box: ["M4 7.5l8-4.5 8 4.5v9L12 21l-8-4.5z", "M4 7.5l8 4.5 8-4.5", "M12 12v9"],
    layers: ["M12 3l9 5-9 5-9-5z", "M3 13l9 5 9-5"],
    list: ["M9 6h11", "M9 12h11", "M9 18h11", ring(5, 6, 1), ring(5, 12, 1), ring(5, 18, 1)],
    terminal: ["M4 6l5 6-5 6", "M12 18h8"],
    sliders: ["M4 6h9", "M19 6h1", "M4 12h3", "M11 12h9", "M4 18h11", "M19 18h1", ring(16, 6, 2), ring(9, 12, 2), ring(17, 18, 2)],
    chart: ["M5 20v-8", "M11 20V5", "M17 20v-5", "M3 20h18"],
    activity: ["M3 12h4l3-8 4 16 3-8h4"],
    key: [ring(8, 15, 4), "M11 12l9-9", "M16.5 6.5l3 3"],
    users: [ring(9, 8, 3.5), "M3 20c0-3.5 2.7-6 6-6s6 2.5 6 6", "M16 4.6a3.5 3.5 0 0 1 0 6.8", "M21 20c0-3-1.6-5.2-4-5.8"],
    database: ["M4 6c0-1.7 3.6-3 8-3s8 1.3 8 3-3.6 3-8 3-8-1.3-8-3z", "M4 6v12c0 1.7 3.6 3 8 3s8-1.3 8-3V6", "M4 12c0 1.7 3.6 3 8 3s8-1.3 8-3"],
    branch: [ring(6, 5, 2), ring(6, 19, 2), ring(18, 7, 2), "M6 7v10", "M18 9c0 5-7 4-11 8.5"],
    globe: [ring(12, 12, 9), "M3 12h18", "M12 3c2.4 2.5 3.7 5.5 3.7 9s-1.3 6.5-3.7 9c-2.4-2.5-3.7-5.5-3.7-9S9.6 5.5 12 3z"],
    bell: ["M6 16v-5a6 6 0 1 1 12 0v5l1.5 2h-15z", "M10 21h4"],
    search: [ring(11, 11, 6.5), "M20 20l-4.4-4.4"],
    "chevron-down": ["M6 9l6 6 6-6"],
    "chevron-up": ["M6 15l6-6 6 6"],
    "chevron-right": ["M9 6l6 6-6 6"],
    "chevron-left": ["M15 6l-6 6 6 6"],
    check: ["M5 12.5l4.5 4.5L19 7"],
    x: ["M6 6l12 12", "M18 6L6 18"],
    plus: ["M12 5v14", "M5 12h14"],
    minus: ["M5 12h14"],
    "alert-triangle": ["M12 4l9 16H3z", "M12 10v4", "M12 17.2v.3"],
    info: [ring(12, 12, 9), "M12 11v5.5", "M12 7.6v.3"],
    "check-circle": [ring(12, 12, 9), "M8 12.5l2.7 2.7L16 9.8"],
    "x-circle": [ring(12, 12, 9), "M9 9l6 6", "M15 9l-6 6"],
    copy: ["M9 9h11v11H9z", "M5 15H4V4h11v1"],
    more: [ring(5, 12, 1), ring(12, 12, 1), ring(19, 12, 1)],
    refresh: ["M20 11a8 8 0 1 0-2.3 5.7", "M20 4v7h-7"],
    external: ["M14 4h6v6", "M20 4l-9 9", "M18 14v6H4V6h6"],
    eye: ["M2 12s3.6-7 10-7 10 7 10 7-3.6 7-10 7S2 12 2 12z", ring(12, 12, 3)],
    "eye-off": ["M3 3l18 18", "M10.6 6.1A10 10 0 0 1 12 6c6.4 0 10 6 10 6a17 17 0 0 1-3 3.6", "M6.6 7.6C3.8 9.3 2 12 2 12s3.6 6 10 6c1.7 0 3.2-.4 4.4-1", "M9.9 9.9a3 3 0 0 0 4.2 4.2"],
    panel: ["M4 4h16v16H4z", "M9 4v16"],
    loader: ["M12 3a9 9 0 1 0 9 9"],
    play: ["M7 4.5v15l12-7.5z"],
    stop: ["M6 6h12v12H6z"],
    trash: ["M4 7h16", "M9 7V4h6v3", "M6 7l1 13h10l1-13"],
    lock: ["M5 11h14v10H5z", "M8 11V7a4 4 0 1 1 8 0v4"]
  };

  function Icon(props) {
    var name = props.name, size = props.size == null ? 16 : props.size;
    var paths = ICONS[name];
    if (!paths) throw new Error("Switchyard.Icon: unknown icon \"" + name + "\". Known: " + Object.keys(ICONS).join(", "));
    var label = props.label;
    return h("svg", {
      className: cx("sy-icon", props.className),
      width: size, height: size, viewBox: "0 0 24 24",
      role: label ? "img" : undefined,
      "aria-label": label || undefined,
      "aria-hidden": label ? undefined : "true",
      focusable: "false",
      style: props.style
    }, paths.map(function (d, i) { return h("path", { key: i, d: d }); }));
  }
  Icon.names = Object.keys(ICONS);

  function renderIcon(icon, size, className) {
    if (!icon) return null;
    if (typeof icon === "string") return h(Icon, { name: icon, size: size, className: className });
    return icon;
  }

  /* ---------- Button ---------- */
  var Button = React.forwardRef(function Button(props, ref) {
    var variant = props.variant || "secondary";
    var size = props.size || "md";
    var loading = !!props.loading;
    var iconSize = size === "sm" ? 14 : 16;
    var rest = omit(props, ["variant", "size", "icon", "iconRight", "loading", "className", "children", "type"]);
    return h("button", Object.assign({}, rest, {
      ref: ref,
      type: props.type || "button",
      disabled: props.disabled || loading,
      "aria-busy": loading || undefined,
      className: cx("sy-btn", "sy-btn-" + variant, size !== "md" && "sy-btn-" + size, props.className)
    }),
    loading ? h(Icon, { name: "loader", size: iconSize, className: "sy-spin" }) : renderIcon(props.icon, iconSize),
    props.children,
    renderIcon(props.iconRight, iconSize));
  });

  var IconButton = React.forwardRef(function IconButton(props, ref) {
    if (!props.label) throw new Error("Switchyard.IconButton: `label` is required (it becomes aria-label).");
    var size = props.size || "md";
    var rest = omit(props, ["icon", "label", "size", "variant", "className", "type"]);
    return h("button", Object.assign({}, rest, {
      ref: ref,
      type: props.type || "button",
      "aria-label": props.label,
      title: props.title || props.label,
      className: cx("sy-iconbtn", size === "sm" && "sy-iconbtn-sm", props.variant === "outline" && "sy-iconbtn-outline", props.className)
    }), renderIcon(props.icon, size === "sm" ? 14 : 16));
  });

  /* ---------- Kbd ---------- */
  function Kbd(props) {
    return h("kbd", { className: cx("sy-kbd", props.className) }, props.children);
  }

  /* ---------- Badge ---------- */
  function Badge(props) {
    var tone = props.tone || "neutral";
    return h("span", {
      className: cx("sy-badge", "sy-badge-" + tone, props.variant === "outline" && "sy-badge-outline", props.dot && "sy-badge-dot", props.className),
      title: props.title
    }, props.children);
  }

  /* ---------- Field ---------- */
  function Field(props) {
    var autoId = useId();
    var child = React.Children.only(props.children);
    var id = props.htmlFor || (child.props && child.props.id) || autoId;
    var descId = id + "-desc";
    var errId = id + "-err";
    var describedBy = cx(props.description && descId, props.error && errId) || undefined;
    var control = React.cloneElement(child, {
      id: id,
      "aria-describedby": cx(child.props["aria-describedby"], describedBy) || undefined,
      "aria-invalid": props.error ? "true" : child.props["aria-invalid"],
      invalid: child.type === Input ? (child.props.invalid || !!props.error) : undefined
    });
    return h("div", { className: cx("sy-field", props.className) },
      props.label ? h("label", { className: "sy-field-label", htmlFor: id }, props.label,
        props.optional ? h("span", { className: "sy-field-opt" }, "optional") : null) : null,
      control,
      props.error
        ? h("div", { className: "sy-field-error", id: errId, role: "alert" }, h(Icon, { name: "alert-triangle", size: 14 }), props.error)
        : props.description ? h("div", { className: "sy-field-desc", id: descId }, props.description) : null);
  }

  /* ---------- Input ---------- */
  var Input = React.forwardRef(function Input(props, ref) {
    var size = props.size || "md";
    var rest = omit(props, ["size", "mono", "icon", "invalid", "className"]);
    var input = h("input", Object.assign({ type: "text" }, rest, {
      ref: ref,
      "aria-invalid": props.invalid ? "true" : props["aria-invalid"],
      className: cx("sy-input", size === "sm" && "sy-input-sm", props.mono && "sy-input-mono", props.icon && "sy-input-icon", props.className)
    }));
    if (!props.icon) return input;
    return h("div", { className: "sy-inputwrap" }, renderIcon(props.icon, 14), input);
  });

  /* ---------- Select ---------- */
  var Select = React.forwardRef(function Select(props, ref) {
    var size = props.size || "md";
    var rest = omit(props, ["size", "options", "className", "children", "placeholder", "invalid"]);
    var opts = props.options
      ? props.options.map(function (o) {
          var v = typeof o === "object" ? o.value : o;
          var l = typeof o === "object" ? (o.label != null ? o.label : o.value) : o;
          return h("option", { key: v, value: v, disabled: o && o.disabled }, l);
        })
      : props.children;
    return h("div", { className: "sy-selectwrap" },
      h("select", Object.assign({}, rest, {
        ref: ref,
        "aria-invalid": props.invalid ? "true" : props["aria-invalid"],
        className: cx("sy-select", size === "sm" && "sy-input-sm", props.className)
      }), props.placeholder ? h("option", { value: "", disabled: true }, props.placeholder) : null, opts),
      h(Icon, { name: "chevron-down", size: 14 }));
  });

  /* ---------- Switch ---------- */
  function Switch(props) {
    var controlled = props.checked !== undefined;
    var st = useState(!!props.defaultChecked);
    var on = controlled ? !!props.checked : st[0];
    var id = useId();
    function toggle() {
      if (props.disabled) return;
      if (!controlled) st[1](!on);
      if (props.onChange) props.onChange(!on);
    }
    var btn = h("button", {
      type: "button", role: "switch", id: props.id || id,
      "aria-checked": on ? "true" : "false",
      "aria-label": props.label ? undefined : props["aria-label"],
      disabled: props.disabled, className: "sy-switch", onClick: toggle, name: props.name
    });
    if (!props.label) return btn;
    return h("label", { className: cx("sy-switchrow", props.className), htmlFor: props.id || id }, btn, h("span", null, props.label));
  }

  /* ---------- CopyField ---------- */
  function copyText(text) {
    if (navigator.clipboard && window.isSecureContext) return navigator.clipboard.writeText(text);
    return new Promise(function (resolve, reject) {
      var ta = document.createElement("textarea");
      ta.value = text; ta.setAttribute("readonly", ""); ta.style.position = "fixed"; ta.style.opacity = "0";
      document.body.appendChild(ta); ta.select();
      try { document.execCommand("copy") ? resolve() : reject(new Error("copy failed")); }
      catch (e) { reject(e); }
      finally { document.body.removeChild(ta); }
    });
  }
  function CopyField(props) {
    var copied = useState(false);
    var shown = useState(!props.secret);
    var timer = useRef(null);
    useEffect(function () { return function () { clearTimeout(timer.current); }; }, []);
    var value = String(props.value == null ? "" : props.value);
    var display = shown[0] ? value : "•".repeat(Math.max(8, Math.min(24, value.length - 4))) + value.slice(-4);
    function onCopy() {
      copyText(value).then(function () {
        copied[1](true);
        clearTimeout(timer.current);
        timer.current = setTimeout(function () { copied[1](false); }, 1500);
        if (props.onCopy) props.onCopy(value);
      }, function () { copied[1](false); });
    }
    return h("div", { className: cx("sy-copy", props.className) },
      h("span", { className: "sy-copy-val", title: shown[0] ? value : undefined }, display),
      props.secret ? h(IconButton, { size: "sm", icon: shown[0] ? "eye-off" : "eye", label: shown[0] ? "Hide value" : "Reveal value", onClick: function () { shown[1](!shown[0]); } }) : null,
      h(IconButton, { size: "sm", icon: copied[0] ? "check" : "copy", label: copied[0] ? "Copied" : "Copy to clipboard", onClick: onCopy }));
  }

  /* ---------- Tabs ---------- */
  function Tabs(props) {
    var items = props.items || [];
    var controlled = props.value !== undefined;
    var st = useState(props.defaultValue != null ? props.defaultValue : (items[0] && items[0].id));
    var value = controlled ? props.value : st[0];
    var refs = useRef({});
    function select(id) {
      if (!controlled) st[1](id);
      if (props.onChange) props.onChange(id);
    }
    function onKey(e) {
      var idx = items.findIndex(function (t) { return t.id === value; });
      var next = null;
      if (e.key === "ArrowRight") next = items[(idx + 1) % items.length];
      else if (e.key === "ArrowLeft") next = items[(idx - 1 + items.length) % items.length];
      else if (e.key === "Home") next = items[0];
      else if (e.key === "End") next = items[items.length - 1];
      if (next) { e.preventDefault(); select(next.id); var el = refs.current[next.id]; if (el) el.focus(); }
    }
    return h("div", { className: cx("sy-tabs", props.className), role: "tablist", "aria-label": props.label, onKeyDown: onKey },
      items.map(function (t) {
        var sel = t.id === value;
        return h("button", {
          key: t.id, type: "button", role: "tab", className: "sy-tab",
          ref: function (el) { refs.current[t.id] = el; },
          "aria-selected": sel ? "true" : "false", tabIndex: sel ? 0 : -1,
          onClick: function () { select(t.id); }
        }, renderIcon(t.icon, 14), t.label, t.count != null ? h("span", { className: "sy-tab-count" }, t.count) : null);
      }));
  }

  /* ---------- Card ---------- */
  function Card(props) {
    var hasHead = props.title || props.actions;
    return h("section", { className: cx("sy-card", props.className) },
      hasHead ? h("header", { className: "sy-card-head" },
        h("div", null,
          props.title ? h("h3", { className: "sy-card-title" }, props.title) : null,
          props.description ? h("p", { className: "sy-card-desc" }, props.description) : null),
        props.actions ? h("div", { className: "sy-row" }, props.actions) : null) : null,
      h("div", { className: props.flush ? "sy-card-flush" : "sy-card-body" }, props.children));
  }

  /* ---------- StatCard ---------- */
  function StatCard(props) {
    var trend = props.trend || "flat";
    var intent = props.intent || (trend === "up" ? "good" : trend === "down" ? "bad" : "neutral");
    var arrow = trend === "up" ? "↑" : trend === "down" ? "↓" : "→";
    var cls = intent === "good" ? "sy-delta-up" : intent === "bad" ? "sy-delta-down" : "sy-delta-flat";
    return h("div", { className: cx("sy-stat", props.className) },
      h("div", { className: "sy-stat-label" }, props.label),
      h("div", { className: "sy-stat-value" }, props.value,
        props.unit ? h("span", { style: { fontSize: "13px", color: "var(--fg-300)", marginLeft: "4px", letterSpacing: 0 } }, props.unit) : null),
      (props.delta != null || props.hint) ? h("div", { className: "sy-stat-foot" },
        props.delta != null ? h("span", { className: cls }, arrow + " " + props.delta) : null,
        props.hint ? h("span", null, props.hint) : null) : null);
  }

  /* ---------- DataTable ---------- */
  function DataTable(props) {
    var columns = props.columns || [];
    var rows = props.rows || [];
    var rowKey = props.rowKey || "id";
    var sortState = useState(props.defaultSort || null);
    var sort = sortState[0];
    var sorted = useMemo(function () {
      if (!sort) return rows;
      var col = columns.find(function (c) { return c.key === sort.key; });
      if (!col) return rows;
      var get = col.sortValue || function (r) { return r[col.key]; };
      var dir = sort.dir === "desc" ? -1 : 1;
      return rows.slice().sort(function (a, b) {
        var x = get(a), y = get(b);
        if (x == null && y == null) return 0;
        if (x == null) return 1;
        if (y == null) return -1;
        if (typeof x === "number" && typeof y === "number") return (x - y) * dir;
        return String(x).localeCompare(String(y), undefined, { numeric: true }) * dir;
      });
    }, [rows, columns, sort]);
    function toggleSort(key) {
      sortState[1](function (s) {
        if (!s || s.key !== key) return { key: key, dir: "asc" };
        if (s.dir === "asc") return { key: key, dir: "desc" };
        return null;
      });
    }
    var clickable = typeof props.onRowClick === "function";
    var keyOf = typeof rowKey === "function" ? rowKey : function (r) { return r[rowKey]; };
    return h("div", { className: cx("sy-tablewrap", props.className) },
      h("table", { className: "sy-table" },
        props.caption ? h("caption", { style: { position: "absolute", width: 1, height: 1, overflow: "hidden", clip: "rect(0 0 0 0)" } }, props.caption) : null,
        h("thead", null, h("tr", null, columns.map(function (c) {
          var active = sort && sort.key === c.key;
          var ariaSort = active ? (sort.dir === "asc" ? "ascending" : "descending") : undefined;
          return h("th", { key: c.key, scope: "col", style: { width: c.width }, className: c.align === "right" ? "sy-right" : undefined, "aria-sort": ariaSort },
            c.sortable
              ? h("button", { type: "button", className: "sy-sort", "aria-sort": ariaSort, onClick: function () { toggleSort(c.key); } }, c.header,
                  h(Icon, { name: active && sort.dir === "desc" ? "chevron-down" : "chevron-up", size: 12, style: { opacity: active ? 1 : 0.4 } }))
              : c.header);
        }))),
        h("tbody", null, sorted.length === 0
          ? h("tr", { className: "sy-table-empty" }, h("td", { colSpan: columns.length || 1 }, props.empty || "No rows"))
          : sorted.map(function (r, i) {
              var k = keyOf(r, i);
              var selected = props.selectedKey != null && props.selectedKey === k;
              return h("tr", {
                key: k != null ? k : i,
                className: clickable ? "sy-clickable" : undefined,
                "aria-selected": props.selectedKey != null ? (selected ? "true" : "false") : undefined,
                tabIndex: clickable ? 0 : undefined,
                onClick: clickable ? function () { props.onRowClick(r); } : undefined,
                onKeyDown: clickable ? function (e) { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); props.onRowClick(r); } } : undefined
              }, columns.map(function (c) {
                return h("td", { key: c.key, className: cx(c.mono && "sy-td-mono", c.align === "right" && "sy-right") }, c.render ? c.render(r) : r[c.key]);
              }));
            }))));
  }

  /* ---------- SettingsRow ---------- */
  function SettingsRow(props) {
    return h("div", { className: cx("sy-setting", props.className) },
      h("div", null,
        h("p", { className: "sy-setting-title" }, props.title),
        props.description ? h("p", { className: "sy-setting-desc" }, props.description) : null),
      h("div", { className: "sy-setting-ctl" }, props.children));
  }

  /* ---------- Sidebar ---------- */
  function Sidebar(props) {
    return h("nav", { className: cx("sy-sidebar", props.className), "aria-label": props.label || "Main" },
      h("div", { className: "sy-sidebar-brand" },
        props.logo
          ? h("img", { className: "sy-sidebar-logo", src: props.logo, alt: props.logoAlt || "" })
          : h("span", { className: "sy-sidebar-mark", "aria-hidden": "true" }),
        props.logo
          ? (props.brand ? h("span", { className: "sy-sidebar-product" }, props.brand) : null)
          : props.brand),
      h("div", { className: "sy-sidebar-scroll" }, (props.sections || []).map(function (s, si) {
        return h("div", { key: s.label || si, className: "sy-nav-section" },
          s.label ? h("div", { className: "sy-nav-label" }, s.label) : null,
          s.items.map(function (it) {
            var cur = it.id === props.value;
            var inner = h(React.Fragment, null, renderIcon(it.icon, 16, null), h("span", null, it.label), it.count != null ? h("span", { className: "sy-nav-count" }, it.count) : null);
            if (it.href) {
              return h("a", { key: it.id, href: it.href, className: "sy-nav-item", "aria-current": cur ? "page" : undefined,
                onClick: props.onSelect ? function (e) { if (!e.metaKey && !e.ctrlKey) { e.preventDefault(); props.onSelect(it.id); } } : undefined,
                style: { textDecoration: "none" } }, inner);
            }
            return h("button", { key: it.id, type: "button", className: "sy-nav-item", "aria-current": cur ? "page" : undefined,
              onClick: function () { if (props.onSelect) props.onSelect(it.id); } }, inner);
          }));
      })),
      props.footer ? h("div", { className: "sy-sidebar-foot" }, props.footer) : null);
  }

  /* ---------- TopBar ---------- */
  function TopBar(props) {
    var onSearch = props.onSearch;
    useEffect(function () {
      if (!onSearch) return undefined;
      function onKey(e) {
        if ((e.metaKey || e.ctrlKey) && (e.key === "k" || e.key === "K")) { e.preventDefault(); onSearch(); }
      }
      window.addEventListener("keydown", onKey);
      return function () { window.removeEventListener("keydown", onKey); };
    }, [onSearch]);
    var crumbs = props.crumbs || [];
    var isMac = typeof navigator !== "undefined" && /Mac|iPhone|iPad/.test(navigator.platform || navigator.userAgent);
    return h("header", { className: cx("sy-topbar", props.className) },
      props.leading || null,
      h("nav", { className: "sy-crumbs", "aria-label": "Breadcrumb" }, crumbs.map(function (c, i) {
        var label = typeof c === "string" ? c : c.label;
        var node = (typeof c === "object" && c.href)
          ? h("a", { className: "sy-crumb", href: c.href, style: { textDecoration: "none" } }, label)
          : h("span", { className: "sy-crumb", "aria-current": i === crumbs.length - 1 ? "page" : undefined }, label);
        return h(React.Fragment, { key: i }, i > 0 ? h("span", { className: "sy-crumb-sep", "aria-hidden": "true" }, "/") : null, node);
      })),
      props.env ? h(Badge, { tone: props.env.tone || "warning", variant: "outline" }, props.env.label) : null,
      h("div", { className: "sy-topbar-spacer" }),
      onSearch ? h("button", { type: "button", className: "sy-search", onClick: onSearch, "aria-keyshortcuts": isMac ? "Meta+K" : "Control+K" },
        h(Icon, { name: "search", size: 14 }), h("span", null, props.searchPlaceholder || "Search"), h(Kbd, null, isMac ? "⌘K" : "Ctrl K")) : null,
      props.actions ? h("div", { className: "sy-row", style: { flexWrap: "nowrap" } }, props.actions) : null);
  }

  /* ---------- PageHeader ---------- */
  function PageHeader(props) {
    return h("div", { className: cx("sy-pagehead", props.className) },
      h("div", null, h("h1", null, props.title), props.description ? h("p", null, props.description) : null),
      props.actions ? h("div", { className: "sy-row" }, props.actions) : null);
  }

  /* ---------- AppShell ---------- */
  function AppShell(props) {
    return h("div", { className: cx("sy-root", "sy-shell", props.className), style: props.height ? { height: props.height } : undefined },
      props.sidebar,
      h("div", { className: "sy-shell-main" },
        props.topbar,
        h("main", { className: "sy-shell-content" }, h("div", { className: "sy-shell-inner" }, props.children))));
  }

  /* ---------- LogViewer ---------- */
  function LogViewer(props) {
    var lines = props.lines || [];
    var ref = useRef(null);
    var follow = props.follow !== false;
    useEffect(function () {
      var el = ref.current;
      if (follow && el) el.scrollTop = el.scrollHeight;
    }, [lines.length, follow]);
    return h("div", { ref: ref, className: cx("sy-logs", props.className), style: { height: props.height || 240 }, role: "log", "aria-live": "polite", tabIndex: 0 },
      lines.map(function (l, i) {
        var lvl = (l.level || "info").toLowerCase();
        return h("div", { key: l.id != null ? l.id : i, className: "sy-log sy-log-" + lvl },
          h("span", { className: "sy-log-ts" }, l.ts),
          h("span", { className: "sy-log-lvl" }, lvl.toUpperCase()),
          h("span", { className: "sy-log-src" }, l.source || ""),
          h("span", { className: "sy-log-msg", title: l.msg }, l.msg));
      }));
  }

  /* ---------- EmptyState ---------- */
  function EmptyState(props) {
    return h("div", { className: cx("sy-empty", props.className) },
      h("span", { className: "sy-empty-icon" }, renderIcon(props.icon || "box", 18)),
      h("h3", null, props.title),
      props.description ? h("p", null, props.description) : null,
      props.action || null);
  }

  /* ---------- Toast ---------- */
  var TOAST_ICON = { success: "check-circle", warning: "alert-triangle", danger: "x-circle", neutral: "info" };
  function Toast(props) {
    var tone = props.tone || "neutral";
    return h("div", { className: cx("sy-toast", "sy-toast-" + tone, props.className), role: tone === "danger" ? "alert" : "status" },
      h(Icon, { name: TOAST_ICON[tone] || "info", size: 16, className: "sy-toast-ico" }),
      h("div", { className: "sy-toast-body" },
        h("p", { className: "sy-toast-title" }, props.title),
        props.description ? h("p", { className: "sy-toast-desc" }, props.description) : null,
        props.action ? h("div", { style: { marginTop: "8px" } }, props.action) : null),
      props.onClose ? h(IconButton, { size: "sm", icon: "x", label: "Dismiss", onClick: props.onClose }) : null);
  }

  var api = {
    AppShell: AppShell, Sidebar: Sidebar, TopBar: TopBar, PageHeader: PageHeader,
    Button: Button, IconButton: IconButton, Icon: Icon, Kbd: Kbd, Badge: Badge,
    Field: Field, Input: Input, Select: Select, Switch: Switch, CopyField: CopyField,
    Tabs: Tabs, Card: Card, StatCard: StatCard, DataTable: DataTable, SettingsRow: SettingsRow,
    LogViewer: LogViewer, EmptyState: EmptyState, Toast: Toast,
    cx: cx
  };
  window.Switchyard = Object.assign(window.Switchyard || {}, api);
})();
