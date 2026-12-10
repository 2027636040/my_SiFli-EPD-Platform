/*
 * SPDX-FileCopyrightText: 2019-2026 SiFli Technologies(Nanjing) Co., Ltd
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Intercepts dlmodule_symbol_find() so dynamically loaded .sap modules resolve
 * RTMSymTab entries exported inside the same SDK .c unit as a wrapped symbol
 * to our __wrap_* implementation instead of bypassing via __real_*.
 */
#include <rtthread.h>
#include <stdint.h>

#ifdef RT_USING_MODULE

typedef struct
{
    const char *name;
    const void *wrap_fn;
} epd_wrap_export_t;

#ifdef RT_USING_THREAD_MEM_CONTEXT
extern rt_err_t __wrap_rt_thread_init(struct rt_thread *thread, const char *name,
                                      void (*entry)(void *parameter), void *parameter,
                                      void *stack_start, rt_uint32_t stack_size,
                                      rt_uint8_t priority, rt_uint32_t tick);
extern rt_err_t __wrap_rt_thread_startup(rt_thread_t thread);
extern rt_err_t __wrap_rt_thread_detach(rt_thread_t thread);
extern rt_err_t __wrap_rt_thread_control(rt_thread_t thread, int cmd, void *arg);
#ifdef RT_USING_HEAP
extern rt_thread_t __wrap_rt_thread_create(const char *name, void (*entry)(void *parameter),
                                           void *parameter, rt_uint32_t stack_size,
                                           rt_uint8_t priority, rt_uint32_t tick);
extern rt_err_t __wrap_rt_thread_delete(rt_thread_t thread);
#endif
#endif

#ifdef GUI_APP_FRAMEWORK
extern int __wrap_gui_app_run(const char *cmd);
extern void __wrap_gui_app_run_now(const char *cmd);
extern int __wrap_gui_app_exit(const char *id);
extern int __wrap_gui_app_run_by_intent(void *intent);
extern void __wrap_gui_app_self_exit(void);
extern void __wrap_gui_app_cleanup(void);
extern void __wrap_gui_app_abort_trans_anim(void);
extern void __wrap_gui_app_cleanup_bg_apps(void);
extern void __wrap_gui_app_cleanup_now(void);
extern void __wrap_gui_app_exec_now(void);
extern int __wrap_gui_app_create_page_ext(const char *pg_id, void *handler, void *usr_data);
extern int __wrap_gui_app_create_page_for_app_ext(const char *app_id, const char *pg_id,
                                                  void *handler, void *user_data, uint32_t mem_size);
extern int __wrap_gui_app_regist_msg_handler_ext(const char *id, void *handler,
                                                 void *usr_data, uint32_t mem_size);
extern void __wrap_gui_app_remove_page(const char *pg_id);
extern void __wrap_gui_app_refr_page(const char *pg_id);
extern int __wrap_gui_app_goback_to_page(const char *pg_id);
extern int __wrap_gui_app_goback(void);
extern int __wrap_gui_app_manual_goback_anim(void);
extern int __wrap_gui_app_fwk_suspend(void);
extern int __wrap_gui_app_fwk_resume(void);
#endif

#ifdef EPD_COMPUTE_ACPU
extern rt_sem_t __wrap_rt_sem_create(const char *name, rt_uint32_t value, rt_uint8_t flag);
extern rt_err_t __wrap_rt_sem_delete(rt_sem_t sem);
extern rt_err_t __wrap_rt_sem_take(rt_sem_t sem, rt_int32_t time);
#endif
extern void __wrap_rt_assert_handler(const char *ex_string, const char *func, rt_size_t line);

static const epd_wrap_export_t s_wrapped_exports[] = {
#ifdef RT_USING_THREAD_MEM_CONTEXT
    { "rt_thread_init",                  (const void *)&__wrap_rt_thread_init                  },
    { "rt_thread_startup",               (const void *)&__wrap_rt_thread_startup               },
    { "rt_thread_detach",                (const void *)&__wrap_rt_thread_detach                },
    { "rt_thread_control",               (const void *)&__wrap_rt_thread_control               },
#ifdef RT_USING_HEAP
    { "rt_thread_create",                (const void *)&__wrap_rt_thread_create                },
    { "rt_thread_delete",                (const void *)&__wrap_rt_thread_delete                },
#endif
#endif
#ifdef GUI_APP_FRAMEWORK
    { "gui_app_run",                     (const void *)&__wrap_gui_app_run                     },
    { "gui_app_run_now",                 (const void *)&__wrap_gui_app_run_now                 },
    { "gui_app_exit",                    (const void *)&__wrap_gui_app_exit                    },
    { "gui_app_run_by_intent",           (const void *)&__wrap_gui_app_run_by_intent           },
    { "gui_app_self_exit",               (const void *)&__wrap_gui_app_self_exit               },
    { "gui_app_cleanup",                 (const void *)&__wrap_gui_app_cleanup                 },
    { "gui_app_abort_trans_anim",        (const void *)&__wrap_gui_app_abort_trans_anim        },
    { "gui_app_cleanup_bg_apps",         (const void *)&__wrap_gui_app_cleanup_bg_apps         },
    { "gui_app_cleanup_now",             (const void *)&__wrap_gui_app_cleanup_now             },
    { "gui_app_exec_now",                (const void *)&__wrap_gui_app_exec_now                },
    { "gui_app_create_page_ext",         (const void *)&__wrap_gui_app_create_page_ext         },
    { "gui_app_create_page_for_app_ext", (const void *)&__wrap_gui_app_create_page_for_app_ext },
    { "gui_app_regist_msg_handler_ext",  (const void *)&__wrap_gui_app_regist_msg_handler_ext  },
    { "gui_app_remove_page",             (const void *)&__wrap_gui_app_remove_page             },
    { "gui_app_refr_page",               (const void *)&__wrap_gui_app_refr_page               },
    { "gui_app_goback_to_page",          (const void *)&__wrap_gui_app_goback_to_page          },
    { "gui_app_goback",                  (const void *)&__wrap_gui_app_goback                  },
    { "gui_app_manual_goback_anim",      (const void *)&__wrap_gui_app_manual_goback_anim      },
    { "gui_app_fwk_suspend",             (const void *)&__wrap_gui_app_fwk_suspend             },
    { "gui_app_fwk_resume",              (const void *)&__wrap_gui_app_fwk_resume              },
#endif
#ifdef EPD_COMPUTE_ACPU
    { "rt_sem_create",                   (const void *)&__wrap_rt_sem_create                   },
    { "rt_sem_delete",                   (const void *)&__wrap_rt_sem_delete                   },
    { "rt_sem_take",                     (const void *)&__wrap_rt_sem_take                     },
#endif
    { "rt_assert_handler",               (const void *)&__wrap_rt_assert_handler               },
};

extern rt_uint32_t __real_dlmodule_symbol_find(const char *sym_str);

rt_uint32_t __wrap_dlmodule_symbol_find(const char *sym_str)
{
    rt_uint32_t addr = __real_dlmodule_symbol_find(sym_str);
    if (!addr || !sym_str)
        return addr;
    for (size_t i = 0; i < sizeof(s_wrapped_exports) / sizeof(s_wrapped_exports[0]); ++i)
    {
        if (rt_strcmp(sym_str, s_wrapped_exports[i].name) == 0)
            return (rt_uint32_t)(uintptr_t)s_wrapped_exports[i].wrap_fn;
    }
    return addr;
}

#endif /* RT_USING_MODULE */
