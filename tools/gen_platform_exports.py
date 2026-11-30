"""Scan main.elf and generate zero-code-bloat RTM_EXPORT table for already-linked public APIs.

Every symbol emitted into src/ui/platform/app_runtime_exports.c is verified to:
1. Already exist in main.elf (so exporting adds ZERO bytes of code section);
2. Be declared in a public (non-private) header;
3. Not already be exported in another translation unit (no duplicate RTMSymTab entries);
4. Exclude memory-accounting/driver/lifecycle internals that dynamic apps must not call.
"""

import argparse
import re
import subprocess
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

# Explicit exclusions even if matching an allowed prefix above.
LVGL_BLOCKED = {
    'lv_obj_allocate_spec_attr',
    'lv_obj_del_anim_ready_cb',
    'lv_obj_destruct',
    'lv_obj_free_id',
    'lv_display_get_driver_data',
    'lv_display_get_event_dsc',
    'lv_display_get_event_count',
    'lv_display_get_refr_timer',
    'lv_display_get_next',
    'lv_indev_get_driver_data',
    'lv_indev_get_read_cb',
    'lv_indev_get_read_timer',
    'lv_indev_get_next',
    'lv_event_add',
    'lv_event_dsc_get_cb',
    'lv_event_dsc_get_user_data',
    'lv_event_get_count',
    'lv_event_get_dsc',
    'lv_draw_buf_dup',
    'lv_draw_buf_invalidate_cache',
    'lv_draw_mask_rect',
    'lv_draw_mask_rect_dsc_init',
    'lv_indev_scroll_handler',
    'lv_indev_scroll_throw_handler',
    'lv_indev_scroll_throw_predict',
    'lv_timer_get_next',
    'lv_font_get_glyph_dsc_fmt_txt',
    'lv_font_get_bitmap_fmt_txt',
    'lv_group_get_default',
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
    """Find RTM_EXPORT(sym) in other source files so regenerating is idempotent."""
    existing = set()
    pat = re.compile(r'\bRTM_EXPORT\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\s*\)')
    exclude_resolved = exclude_file.resolve()
    for path in (ROOT / 'src').rglob('*.c'):
        if path.resolve() == exclude_resolved:
            continue
        existing.update(pat.findall(path.read_text(encoding='utf-8', errors='replace')))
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
    if sym in LVGL_BLOCKED:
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--elf', type=Path, default=DEFAULT_ELF)
    parser.add_argument('--output', type=Path, default=DEFAULT_OUT)
    parser.add_argument('--nm', default='arm-none-eabi-nm')
    parser.add_argument('--dry-run', action='store_true')
    args = parser.parse_args()
    generate(args.elf, args.output, nm_bin=args.nm, dry_run=args.dry_run)


if __name__ == '__main__':
    main()
