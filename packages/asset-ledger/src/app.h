#ifndef APP_H
#define APP_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include <sqlite3.h>
#include <json-c/json.h>
#include "mongoose.h"

/* ---------- embedded static files ---------- */
typedef struct {
    const char *path;
    const char *mime;
    const unsigned char *data;
    unsigned int len;
} emb_file;
const emb_file *embed_find(const char *path);
int embed_count(void);
const emb_file *embed_at(int i);

/* ---------- database ---------- */
extern sqlite3 *g_db;
int  db_open(const char *path);
void db_close(void);
int  db_migrate(void);
void db_seed_templates(void);
int db_begin(void);   /* 0 = 拿写锁失败（并发冲突），调用方回 503 */
void db_commit(void);
void db_rollback(void);
int  db_has_column(const char *table, const char *col);
const char *db_path(void);
int  db_backup(const char *dest);

/* ---------- generic reference-table column registry ---------- */
typedef struct {
    const char *name;    /* column name                 */
    const char *ctype;   /* INTEGER / TEXT / REAL       */
    int         writable;/* included in INSERT/UPDATE   */
} col_def;

typedef struct {
    const char  *table;   /* table name                  */
    const char  *order;   /* ORDER BY clause             */
    const char  *label;   /* human label (messages)      */
    const col_def *cols;
    int          ncols;
} entity_def;

/* Generic CRUD over reference tables. Returned json_object is owned by caller. */
json_object *entity_list(const entity_def *e, const char *where);
json_object *entity_get(const entity_def *e, long id);
int entity_insert(const entity_def *e, json_object *obj, long *newid, char *err, size_t errlen);
int entity_update(const entity_def *e, long id, json_object *obj, char *err, size_t errlen);
int entity_delete(const entity_def *e, long id, char *err, size_t errlen);

const entity_def *entity_find(const char *path_seg);

/* ---------- ports ---------- */
json_object *ports_list(long asset_id);
json_object *port_get_full(long port_id);   /* S12 单端口含对端/所属设备 join 字段 */
json_object *ports_trace(long port_id);   /* G6 多跳链路追踪（只读） */
json_object *topology_full(void);         /* 全网拓扑：全部设备+链路（导航直接进拓扑图） */
void ports_after_save(long port_id);
long db_ports_ensure_peer(long peer_asset, const char *port_no, const char *link_type);
void port_sfp_sync(long port_id);   /* 光纤口上线自动插光模块 / 下线回收 */
int assets_ensure_doors(long asset_id);   /* 按模型 components 补齐门端子（四门控制器） */

/* ---------- circuits（配电箱回路 = 交换机的端口） ---------- */
void circuits_after_save(long circuit_id);         /* 双向镜像 + 旧镜像清理（同 ports_after_save） */
json_object *circuits_trace(long circuit_id);     /* 配电拓扑多跳追踪（与 ports_trace 同构） */
json_object *components_trace(long component_id); /* 自定义组件关联链路追踪（与 ports_trace 同构） */
long db_circuits_ensure_peer(long peer_asset, const char *circuit_no);

/* ---------- assets (rich joins + filters) ---------- */
json_object *assets_list(const struct mg_str *query, json_object **out);
json_object *assets_get(long id);
int assets_insert(json_object *obj, long *newid, char *err, size_t errlen);
int assets_update(long id, json_object *obj, char *err, size_t errlen);
int assets_delete(long id, char *err, size_t errlen);
json_object *assets_stats(void);
json_object *search_all(const char *q, int limit);   /* 全局模糊搜索（资产/机柜/端口） */
char *assets_export_csv(void);
int csv_import(const char *csv, size_t len, json_object **out,
                char *err, size_t errlen);   /* 设备清单 CSV 批量导入 */
int assets_gen_ports(long asset_id, int count, int sfp);
int assets_gen_ports_template(long asset_id, const char *tpl);
int assets_apply_component_params(long asset_id, const char *json_text);
long port_peer_asset(long port_id);
int doors_gen(long asset_id, int n);
void asset_set_ip(long asset_id, const char *ip);
void assets_clear_cabinet(long cabinet_id);
void assets_clear_location(long location_id);

/* ---------- misc helpers ---------- */
/* 运行时从内嵌 app.js 提取的构建号（与 index.html ?v= 指纹同源）。
   main.c 里静态 g_build_id，经此访问器供 /api/health 用——
   不用 -DBUILD_ID 宏（make 不跟踪 CFLAGS 变化，宏会滞后于实际版本）。 */
const char *app_build_id(void);
json_object *json_reply_error(int code, const char *msg);
const char *json_str_field(json_object *o, const char *name); /* NUL-terminated or NULL */
long        json_int_field(json_object *o, const char *name);
const char *asset_status_default(void);
int         db_affected(sqlite3_stmt *stmt);

/* ---------- http api ---------- */
void api_handle(struct mg_connection *c, struct mg_http_message *hm);

#endif /* APP_H */
