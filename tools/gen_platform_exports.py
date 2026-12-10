"""Scan main.elf and generate zero-code-bloat RTM_EXPORT table for already-linked public APIs.

Every symbol emitted into src/ui/platform/app_runtime_exports.c is verified to:
1. Already exist in main.elf (so exporting adds ZERO bytes of code section);
2. Be declared in a public (non-private) header;
3. Not already be exported in another translation unit (no duplicate RTMSymTab entries);
4. Exclude memory-accounting/driver/lifecycle internals that dynamic apps must not call.
"""

import argparse
import re
import struct
import subprocess
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_ELF = ROOT / 'project/build_sf32lb57-epd-gyd7n6_hcpu/main.elf'
DEFAULT_OUT = ROOT / 'src/ui/platform/app_runtime_exports.c'

# Public LVGL prefixes safe for dynamic applications and custom/external LVGL widgets.
LVGL_ALLOWED_PREFIXES = (
    'lv_anim_',
    'lv_arc_',
    'lv_area_',
    'lv_atan2',
    'lv_bar_',
    'lv_button_',
    'lv_buttonmatrix_',
    'lv_calendar_',
    'lv_canvas_',
    'lv_chart_',
    'lv_checkbox_',
    'lv_color_',
    'lv_color16_',
    'lv_color24_',
    'lv_color32_',
    'lv_cubic_bezier',
    'lv_display_get_',
    'lv_dpx',
    'lv_draw_arc',
    'lv_draw_border_',
    'lv_draw_box_shadow_',
    'lv_draw_buf_adjust_stride',
    'lv_draw_buf_align',
    'lv_draw_buf_clear',
    'lv_draw_buf_copy',
    'lv_draw_buf_dup',
    'lv_draw_buf_from_image',
    'lv_draw_buf_goto_xy',
    'lv_draw_buf_image_stride',
    'lv_draw_buf_invalidate_cache',
    'lv_draw_buf_set_palette',
    'lv_draw_buf_to_image',
    'lv_draw_fill_',
    'lv_draw_image',
    'lv_draw_label',
    'lv_draw_line',
    'lv_draw_mask_',
    'lv_draw_rect',
    'lv_draw_triangle',
    'lv_draw_vector_',
    'lv_dropdown_',
    'lv_dropdownlist_',
    'lv_event_',
    'lv_flex_',
    'lv_font_',
    'lv_grid_',
    'lv_group_',
    'lv_image_align',
    'lv_image_class',
    'lv_image_create',
    'lv_image_get_',
    'lv_image_set_',
    'lv_indev_get_',
    'lv_indev_reset',
    'lv_indev_scroll_',
    'lv_indev_wait_release',
    'lv_keyboard_',
    'lv_label_',
    'lv_layer_top',
    'lv_led_',
    'lv_line_',
    'lv_list_',
    'lv_map',
    'lv_menu_',
    'lv_msgbox_',
    'lv_obj_',
    'lv_palette_',
    'lv_pct',
    'lv_point_',
    'lv_pow',
    'lv_roller_',
    'lv_scale_',
    'lv_slider_',
    'lv_spangroup_',
    'lv_spinbox_',
    'lv_spinner_',
    'lv_style_',
    'lv_switch_',
    'lv_table_',
    'lv_tabview_',
    'lv_text_',
    'lv_textarea_',
    'lv_theme_apply',
    'lv_theme_default_get',
    'lv_theme_get_',
    'lv_tick_diff',
    'lv_tileview_',
    'lv_timer_get_',
    'lv_timer_ready',
    'lv_timer_set_cb',
    'lv_trigo_',
    'lv_utils_bsearch',
    'lv_win_',
)

# LVGL APIs intercepted via EPD_RTM_EXPORT_ALIAS in src/ui/platform/app_lv_proxy.c.
# app_runtime_exports.c must NEVER emit raw RTM_EXPORT() entries for these, and
# --verify-elf checks that RTMSymTab points each symbol to its epd_lv_proxy_* impl.
LVGL_PROXIED = {
    'lv_layer_top': 'epd_lv_proxy_layer_top',
    'lv_display_get_layer_top': 'epd_lv_proxy_display_get_layer_top',
    'lv_screen_active': 'epd_lv_proxy_screen_active',
    'lv_display_get_screen_active': 'epd_lv_proxy_display_get_screen_active',
    'lv_obj_create': 'epd_lv_proxy_obj_create',
    'lv_obj_set_parent': 'epd_lv_proxy_obj_set_parent',
    'lv_obj_add_event_cb': 'epd_lv_proxy_obj_add_event_cb',
    'lv_obj_remove_event_cb': 'epd_lv_proxy_obj_remove_event_cb',
    'lv_obj_remove_event_cb_with_user_data': 'epd_lv_proxy_obj_remove_event_cb_with_user_data',
    'lv_obj_remove_event': 'epd_lv_proxy_obj_remove_event',
    'lv_obj_remove_event_dsc': 'epd_lv_proxy_obj_remove_event_dsc',
    'lv_event_get_user_data': 'epd_lv_proxy_event_get_user_data',
    'lv_display_add_event_cb': 'epd_lv_proxy_display_add_event_cb',
    'lv_display_remove_event_cb_with_user_data': 'epd_lv_proxy_display_remove_event_cb_with_user_data',
    'lv_timer_create': 'epd_lv_proxy_timer_create',
    'lv_timer_delete': 'epd_lv_proxy_timer_delete',
    'lv_timer_set_cb': 'epd_lv_proxy_timer_set_cb',
    'lv_timer_get_user_data': 'epd_lv_proxy_timer_get_user_data',
    'lv_timer_set_repeat_count': 'epd_lv_proxy_timer_set_repeat_count',
    'lv_async_call': 'epd_lv_proxy_async_call',
    'lv_async_call_cancel': 'epd_lv_proxy_async_call_cancel',
    'lv_anim_start': 'epd_lv_proxy_anim_start',
    'lv_anim_delete': 'epd_lv_proxy_anim_delete',
    'lv_anim_get': 'epd_lv_proxy_anim_get',
    'lv_anim_set_user_data': 'epd_lv_proxy_anim_set_user_data',
    'lv_anim_get_user_data': 'epd_lv_proxy_anim_get_user_data',
    'lv_anim_timeline_create': 'epd_lv_proxy_anim_timeline_create',
    'lv_anim_timeline_delete': 'epd_lv_proxy_anim_timeline_delete',
    'lv_anim_timeline_add': 'epd_lv_proxy_anim_timeline_add',
    'lv_group_create': 'epd_lv_proxy_group_create',
    'lv_group_delete': 'epd_lv_proxy_group_delete',
    'lv_group_set_focus_cb': 'epd_lv_proxy_group_set_focus_cb',
    'lv_group_set_edge_cb': 'epd_lv_proxy_group_set_edge_cb',
}

# Explicit exclusions even if matching an allowed prefix above.
LVGL_BLOCKED = {
    'lv_obj_allocate_spec_attr',
    'lv_obj_class_create_obj',
    'lv_obj_class_init_obj',
    'lv_obj_del_anim_ready_cb',
    'lv_obj_delete_async',
    'lv_obj_delete_delayed',
    'lv_obj_destruct',
    'lv_obj_event_base',
    'lv_obj_free_id',
    'lv_obj_get_event_count',
    'lv_obj_get_event_dsc',
    'lv_obj_send_event',
    'lv_obj_set_layout',
    'lv_obj_tree_walk',
    'lv_layout_register',
    'lv_layer_sys',
    'lv_layer_bottom',
    'lv_screen_load',
    'lv_screen_load_anim',
    'lv_display_load_screen',
    'lv_display_get_layer_sys',
    'lv_display_get_layer_bottom',
    'lv_display_get_screen_prev',
    'lv_display_get_driver_data',
    'lv_display_get_event_dsc',
    'lv_display_get_event_count',
    'lv_display_delete_event',
    'lv_display_send_event',
    'lv_display_register_vsync_event',
    'lv_display_unregister_vsync_event',
    'lv_display_send_vsync_event',
    'lv_display_get_refr_timer',
    'lv_display_get_next',
    'lv_indev_get_active_obj',
    'lv_indev_get_display',
    'lv_indev_get_driver_data',
    'lv_indev_get_group',
    'lv_indev_get_next',
    'lv_indev_get_read_cb',
    'lv_indev_get_read_timer',
    'lv_indev_get_scroll_obj',
    'lv_indev_reset',
    'lv_indev_set_group',
    'lv_indev_set_read_cb',
    'lv_event_add',
    'lv_event_dsc_get_cb',
    'lv_event_dsc_get_user_data',
    'lv_event_get_count',
    'lv_event_get_dsc',
    'lv_event_remove',
    'lv_event_remove_all',
    'lv_event_remove_dsc',
    'lv_event_send',
    'lv_draw_buf_dup',
    'lv_draw_buf_invalidate_cache',
    'lv_draw_mask_rect',
    'lv_draw_mask_rect_dsc_init',
    'lv_indev_scroll_handler',
    'lv_indev_scroll_throw_handler',
    'lv_indev_scroll_throw_predict',
    'lv_timer_get_next',
    'lv_timer_handler',
    'lv_timer_handler_set_resume_cb',
    'lv_timer_set_user_data',
    'lv_anim_custom_delete',
    'lv_anim_custom_get',
    'lv_anim_delete_all',
    'lv_anim_get_timer',
    'lv_anim_timeline_merge',
    'lv_font_get_glyph_dsc_fmt_txt',
    'lv_font_get_bitmap_fmt_txt',
    'lv_group_by_index',
    'lv_group_get_count',
    'lv_group_get_default',
    'lv_group_set_default',
}

LVGL_BLOCKED_SUBSTRINGS = (
    '_private',
    '_internal',
    '_init_gen',
    '_deinit',
    '_driver_',
    '_flush',
    '_malloc',
    '_free',
    '_realloc',
    '_calloc',
    '_zalloc',
    '_mem_',
    '_dup',
    'execution_context',
)

# Already-linked cJSON public APIs (never cJSON_InitHooks!).
CJSON_CANDIDATES = (
    'cJSON_IsBool',
    'cJSON_IsFalse',
    'cJSON_IsTrue',
    'cJSON_IsNull',
    'cJSON_IsInvalid',
    'cJSON_IsRaw',
    'cJSON_GetStringValue',
    'cJSON_GetNumberValue',
    'cJSON_HasObjectItem',
    'cJSON_Parse',
    'cJSON_ParseWithLength',
    'cJSON_ParseWithLengthOpts',
    'cJSON_CreateNull',
    'cJSON_CreateTrue',
    'cJSON_CreateFalse',
    'cJSON_CreateBool',
    'cJSON_CreateNumber',
    'cJSON_CreateString',
    'cJSON_CreateArray',
    'cJSON_CreateObject',
    'cJSON_AddItemToArray',
    'cJSON_AddItemToObject',
    'cJSON_AddStringToObject',
    'cJSON_AddNumberToObject',
    'cJSON_AddBoolToObject',
    'cJSON_AddNullToObject',
    'cJSON_Print',
    'cJSON_PrintUnformatted',
    'cJSON_PrintPreallocated',
)

# Already-linked safe libc / POSIX / math APIs (never raw malloc/free!).
LIBC_CANDIDATES = (
    # <string.h> / <strings.h>
    'strnlen',
    'strncat',
    'strcasecmp',
    'strncasecmp',
    'strspn',
    'strcspn',
    'strtok',
    'strtok_r',
    # <stdlib.h>
    'abs',
    'labs',
    'llabs',
    'div',
    'ldiv',
    'atol',
    'atof',
    'strtoll',
    'strtoull',
    'strtof',
    # <stdio.h> (buffered file I/O; POSIX open/read/write already exported)
    'fopen',
    'fclose',
    'fread',
    'fseek',
    'ftell',
    'fgets',
    'fputs',
    'fprintf',
    'feof',
    'ferror',
    'fflush',
    'rewind',
    'vsprintf',
    'vsscanf',
    # <time.h>
    'gmtime',
    'gmtime_r',
    'difftime',
    # <math.h>
    'sin', 'cos', 'tan', 'asin', 'acos', 'atan', 'atan2',
    'sqrt', 'pow', 'exp', 'log', 'log10', 'floor', 'ceil', 'round', 'fabs', 'fmod', 'frexp', 'ldexp',
    'sinf', 'cosf', 'tanf', 'asinf', 'acosf', 'atanf', 'atan2f',
    'sqrtf', 'powf', 'expf', 'logf', 'log10f', 'floorf', 'ceilf', 'roundf', 'fabsf', 'fmodf',
)


def scan_elf(elf_path, nm_bin='arm-none-eabi-nm'):
    out = subprocess.check_output([nm_bin, '--defined-only', str(elf_path)], text=True)
    defined_funcs = set()
    defined_data = set()
    exported = set()
    for line in out.splitlines():
        parts = line.split()
        if len(parts) != 3:
            continue
        _, stype, name = parts
        if stype in ('T', 'W'):
            defined_funcs.add(name)
        elif stype in ('R', 'D', 'G', 'B'):
            defined_data.add(name)
        if name.startswith('__rtmsym_') and not name.endswith('_name'):
            exported.add(name[len('__rtmsym_'):])
    return defined_funcs, defined_data, exported


def scan_existing_source_exports(exclude_file):
    """Find RTM_EXPORT(sym) and EPD_RTM_EXPORT_ALIAS(fn, sym) in other source files."""
    existing = set()
    pat = re.compile(r'\bRTM_EXPORT\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)')
    alias_pat = re.compile(r'\bEPD_RTM_EXPORT_ALIAS\s*\(\s*[A-Za-z_][A-Za-z0-9_]*\s*,\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)')
    exclude_resolved = exclude_file.resolve()
    for path in (ROOT / 'src').rglob('*.c'):
        if path.resolve() == exclude_resolved:
            continue
        text = path.read_text(encoding='utf-8', errors='replace')
        existing.update(pat.findall(text))
        existing.update(alias_pat.findall(text))
    return existing


def scan_lvgl_public_declarations():
    lvgl_src = ROOT / 'SiFli-SDK/external/lvgl_v9/src'
    if not lvgl_src.is_dir():
        lvgl_src = next((ROOT / 'SiFli-SDK').rglob('lv_obj.h')).parents[1]
    funcs = set()
    classes = set()
    for h in lvgl_src.rglob('*.h'):
        if '_private' in h.name or 'internal' in h.parts or 'libs' in h.parts:
            continue
        txt = h.read_text(encoding='utf-8', errors='replace')
        txt = re.sub(r'/\*.*?\*/', '', txt, flags=re.S)
        txt = re.sub(r'//.*', '', txt)
        for m in re.finditer(
            r'^[ \t]*(?:extern[ \t]+)?(?:const[ \t]+)?[A-Za-z_][\w\s\*]*?\b(lv_[a-z0-9_]+)\s*\([^;]*\)\s*;',
            txt,
            re.M,
        ):
            line_start = txt.rfind('\n', 0, m.start()) + 1
            prefix = txt[line_start:m.start()]
            if 'static' in prefix or 'typedef' in prefix or '#' in prefix:
                continue
            funcs.add(m.group(1))
        for m in re.finditer(
            r'LV_ATTRIBUTE_EXTERN_DATA\s+extern\s+const\s+lv_obj_class_t\s+(lv_[a-z0-9_]+_class)\s*;',
            txt,
        ):
            classes.add(m.group(1))
    return funcs, classes


def lvgl_symbol_allowed(sym):
    if sym in LVGL_BLOCKED or sym in LVGL_PROXIED:
        return False
    if any(sub in sym for sub in LVGL_BLOCKED_SUBSTRINGS):
        return False
    return sym.startswith(LVGL_ALLOWED_PREFIXES)


def generate(elf_path, out_path, nm_bin='arm-none-eabi-nm', dry_run=False):
    defined_funcs, defined_data, elf_exported = scan_elf(elf_path, nm_bin)
    defined_all = defined_funcs | defined_data
    other_src_exports = scan_existing_source_exports(out_path)
    # Exclude symbols already exported in SDK/RT-Thread or other project C files.
    # (When regenerating over an existing app_runtime_exports.c, ignore symbols only in out_path.)
    out_existing = set()
    if out_path.is_file():
        out_existing = set(
            re.findall(r'\bRTM_EXPORT\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)',
                       out_path.read_text(encoding='utf-8', errors='replace'))
        )
    already_exported = (elf_exported - out_existing) | other_src_exports

    lv_pub_funcs, lv_pub_classes = scan_lvgl_public_declarations()
    lv_exports = sorted(
        sym for sym in ((lv_pub_funcs | lv_pub_classes) & defined_all)
        if sym not in already_exported and lvgl_symbol_allowed(sym)
    )
    cjson_exports = sorted(
        sym for sym in CJSON_CANDIDATES
        if sym in defined_funcs and sym not in already_exported
    )
    libc_exports = sorted(
        sym for sym in LIBC_CANDIDATES
        if sym in defined_funcs and sym not in already_exported
    )

    lines = [
        '/* Auto-generated by tools/gen_platform_exports.py from main.elf.',
        ' * Exports ONLY public LVGL, cJSON, and libc/POSIX/math symbols already',
        ' * linked in the firmware image (zero added code sections).',
        ' */',
        '#include <rtthread.h>',
        '#include <rtm.h>',
        '#include <math.h>',
        '#include <stdio.h>',
        '#include <stdlib.h>',
        '#include <string.h>',
        '#include <strings.h>',
        '#include <time.h>',
        '#include <cJSON.h>',
        '#ifdef EPD_USE_LVGL',
        '#include "lvgl.h"',
        '#endif',
        '',
        '/* Already-linked cJSON public helpers */',
    ]
    for sym in cjson_exports:
        lines.append(f'RTM_EXPORT({sym});')
    lines.append('')
    lines.append('/* Already-linked libc / POSIX / math helpers */')
    for sym in libc_exports:
        lines.append(f'RTM_EXPORT({sym});')
    lines.append('')
    lines.append('#ifdef EPD_USE_LVGL')
    lines.append('/* Already-linked LVGL v9 public APIs & widget classes */')
    for sym in lv_exports:
        lines.append(f'RTM_EXPORT({sym});')
    lines.append('#endif')
    lines.append('')

    content = '\n'.join(lines)
    est_bytes = sum(8 + len(s) + 1 for s in (lv_exports + cjson_exports + libc_exports))
    groups = Counter('_'.join(s.split('_')[:2]) for s in lv_exports)
    print(f'LVGL exports  : {len(lv_exports)} (groups: {groups.most_common(12)})')
    print(f'cJSON exports : {len(cjson_exports)} -> {cjson_exports}')
    print(f'libc exports  : {len(libc_exports)} -> {libc_exports}')
    print(f'Total new     : {len(lv_exports) + len(cjson_exports) + len(libc_exports)} (~{est_bytes:,} B RTMSymTab + strings, 0 B new code)')

    if not dry_run:
        out_path.write_text(content, encoding='utf-8')
        print(f'Wrote {out_path}')


def _read_rtmsymtab_from_elf(elf_path, tab_vaddr_range=None):
    """Parse 32-bit little-endian ELF sections and decode every RTMSymTab (addr, name) entry."""
    data = Path(elf_path).read_bytes()
    if data[:4] != b'\x7fELF' or data[4] != 1 or data[5] != 1:
        raise ValueError(f'Expected 32-bit little-endian ELF: {elf_path}')
    e_shoff = struct.unpack_from('<I', data, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', data, 46)
    sections = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from('<IIIIII', data, off)
        sections.append((sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size))
    shstr_off = sections[e_shstrndx][4]

    def section_name(idx):
        end = data.index(b'\x00', shstr_off + idx)
        return data[shstr_off + idx:end].decode('ascii', errors='replace')

    alloc_sections = []
    symtab_sec = None
    for sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size in sections:
        name = section_name(sh_name)
        if name == 'RTMSymTab':
            symtab_sec = (sh_addr, sh_offset, sh_size)
        if (sh_flags & 0x2) and sh_type != 8 and sh_size > 0:  # SHF_ALLOC and not SHT_NOBITS
            alloc_sections.append((sh_addr, sh_offset, sh_size))

    if symtab_sec is None and tab_vaddr_range is not None:
        start_va, end_va = tab_vaddr_range
        size = end_va - start_va
        for sh_addr, sh_offset, sh_size in alloc_sections:
            if sh_addr <= start_va and end_va <= sh_addr + sh_size:
                symtab_sec = (start_va, sh_offset + (start_va - sh_addr), size)
                break

    if symtab_sec is None:
        raise ValueError(f'RTMSymTab section or __rtmsymtab_start..end range not found in {elf_path}')

    def read_cstr(vaddr):
        for sh_addr, sh_offset, sh_size in alloc_sections:
            if sh_addr <= vaddr < sh_addr + sh_size:
                file_off = sh_offset + (vaddr - sh_addr)
                end = data.index(b'\x00', file_off)
                return data[file_off:end].decode('ascii', errors='replace')
        raise ValueError(f'RTMSymTab string address 0x{vaddr:08x} not in any SHF_ALLOC section')

    entries = []
    _, tab_off, tab_size = symtab_sec
    for pos in range(tab_off, tab_off + tab_size, 8):
        addr, name_ptr = struct.unpack_from('<II', data, pos)
        if addr == 0 and name_ptr == 0:
            continue
        entries.append((addr, read_cstr(name_ptr)))
    return entries


def verify_elf(elf_path, nm_bin='arm-none-eabi-nm'):
    """Enforce build-time isolation invariants on RTMSymTab in main.elf."""
    out = subprocess.check_output([nm_bin, '--defined-only', str(elf_path)], text=True)
    addr_to_names = {}
    name_to_addr = {}
    exec_ctx_syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) != 3:
            continue
        addr_s, stype, name = parts
        addr = int(addr_s, 16) & ~1
        if 'lv_execution_context' in name:
            exec_ctx_syms.append(name)
        if stype in ('T', 't', 'W', 'w', 'R', 'r', 'D', 'd', 'G', 'B'):
            addr_to_names.setdefault(addr, set()).add(name)
            if name not in name_to_addr or stype in ('T', 'R', 'D'):
                name_to_addr[name] = addr

    tab_range = None
    if '__rtmsymtab_start' in name_to_addr and '__rtmsymtab_end' in name_to_addr:
        tab_range = (name_to_addr['__rtmsymtab_start'], name_to_addr['__rtmsymtab_end'])
    entries = _read_rtmsymtab_from_elf(elf_path, tab_vaddr_range=tab_range)
    errors = []

    if exec_ctx_syms:
        errors.append(f'Forbidden lv_execution_context symbols still linked: {sorted(exec_ctx_syms)[:8]}')

    seen = {}
    explicit_lv_mem_exports = {'lv_malloc', 'lv_malloc_zeroed', 'lv_realloc', 'lv_free'}
    for addr, name in entries:
        if name in seen:
            errors.append(f'Duplicate RTMSymTab export: {name}')
        seen[name] = addr
        if name in LVGL_BLOCKED:
            errors.append(f'Blocked LVGL symbol exported in RTMSymTab: {name}')
        if (name.startswith('lv_') and name not in explicit_lv_mem_exports and
                any(sub in name for sub in LVGL_BLOCKED_SUBSTRINGS)):
            errors.append(f'Blocked LVGL substring symbol exported in RTMSymTab: {name}')

    for exported_name, expected_impl in sorted(LVGL_PROXIED.items()):
        if exported_name not in seen:
            errors.append(f'Missing required proxied export in RTMSymTab: {exported_name} -> {expected_impl}')
            continue
        actual_addr = seen[exported_name] & ~1
        resolved = addr_to_names.get(actual_addr, set())
        if expected_impl not in resolved:
            errors.append(
                f'Proxied export {exported_name} points to 0x{actual_addr:08x} ({sorted(resolved)}), '
                f'expected {expected_impl}'
            )

    # Driver-private firmware hooks whose callers live strictly inside resident
    # SDK/driver code (LCD, SDIO bridge, WLAN shutdown) and are not part of the
    # dynamic .sap isolation boundary.
    wrap_firmware_only_exempt = {
        'rt_device_set_tx_complete',
        'rt_mb_init',
        'rt_mb_recv',
        'rt_mb_send',
        'rt_thread_suspend',
    }
    wrap_table_path = ROOT / 'src/platform/epd_symbol_wrap.c'
    wrapped_in_elf = sorted(
        n[len('__wrap_'):] for n in name_to_addr if n.startswith('__wrap_')
    )
    wrapped_exported = [
        s for s in wrapped_in_elf
        if s in seen and s != 'dlmodule_symbol_find' and s not in wrap_firmware_only_exempt
    ]
    if wrapped_exported:
        if '__wrap_dlmodule_symbol_find' not in name_to_addr:
            errors.append('Wrapped RTMSymTab symbols exist without __wrap_dlmodule_symbol_find')
        wrap_src = wrap_table_path.read_text(encoding='utf-8') if wrap_table_path.is_file() else ''
        registered_wraps = set(re.findall(r'\{\s*"([^"]+)"\s*,', wrap_src))
        for sym in wrapped_exported:
            actual_addr = seen[sym] & ~1
            resolved = addr_to_names.get(actual_addr, set())
            if f'__wrap_{sym}' not in resolved and sym not in registered_wraps:
                errors.append(
                    f'RTMSymTab export {sym} has --wrap={sym} in main.elf but is not intercepted '
                    f'in src/platform/epd_symbol_wrap.c'
                )

    if errors:
        print('RTMSymTab ELF verification FAILED:', file=sys.stderr)
        for err in errors:
            print(f'  - {err}', file=sys.stderr)
        return False

    print(
        f'RTMSymTab ELF verification OK: {len(entries)} unique exports, '
        f'{len(LVGL_PROXIED)}/{len(LVGL_PROXIED)} LVGL proxies verified, '
        f'{len(wrapped_exported)} wrapped RTMSymTab exports verified, '
        f'0 blocked symbols, 0 lv_execution_context symbols.'
    )
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--elf', type=Path, default=DEFAULT_ELF)
    parser.add_argument('--output', type=Path, default=DEFAULT_OUT)
    parser.add_argument('--nm', default='arm-none-eabi-nm')
    parser.add_argument('--dry-run', action='store_true')
    parser.add_argument('--verify-elf', action='store_true',
                        help='Verify RTMSymTab proxy bindings and blocked symbols in --elf')
    args = parser.parse_args()
    if args.verify_elf:
        sys.exit(0 if verify_elf(args.elf, nm_bin=args.nm) else 1)
    generate(args.elf, args.output, nm_bin=args.nm, dry_run=args.dry_run)


if __name__ == '__main__':
    main()
