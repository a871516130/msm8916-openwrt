#include "app.h"

/* ---------- helpers ---------- */

static void send_json(struct mg_connection *c, int code, json_object *o) {
    const char *s = json_object_to_json_string(o);
    mg_http_reply(c, code,
                  "Content-Type: application/json; charset=utf-8\r\n"
                  "Cache-Control: no-cache\r\n",
                  "%s", s ? s : "{}");
}

static void send_error(struct mg_connection *c, int code, const char *msg) {
    json_object *o = json_reply_error(code, msg);
    send_json(c, code, o);
    json_object_put(o);
}

static void send_ok(struct mg_connection *c, json_object *o) {
    send_json(c, 200, o);
    json_object_put(o);
}

/* 开事务的守门：db_begin 失败（并发写冲突）就回 503 让客户端重试。
   否则后续语句会逐条自动提交、db_commit/db_rollback 变空操作，
   失败路径回滚不了，可能「资产已建、门端子/组件实例没建」。 */
static int tx_begin(struct mg_connection *c) {
    if (!db_begin()) { send_error(c, 503, "数据库忙，请重试"); return 0; }
    return 1;
}

/* Parse the request body as a JSON object. On failure returns NULL.
   Bodies over 1 MiB are rejected up front (low-memory target; a huge body
   would otherwise trigger an equally large malloc). */
#define MAX_BODY (1024u * 1024u)
static json_object *parse_body(struct mg_http_message *hm) {
    size_t n = hm->body.len;
    if (n > MAX_BODY) return NULL;
    char *buf = malloc(n + 1);
    if (!buf) return NULL;
    memcpy(buf, hm->body.buf, n);
    buf[n] = 0;
    json_object *o = json_tokener_parse(buf);
    free(buf);
    return o;
}

static int is_method(struct mg_http_message *hm, const char *m) {
    return mg_strcmp(hm->method, mg_str(m)) == 0;
}

/* 父实体删除 → 解除子表对它的引用（置 NULL）。
   assets 的各 ref 列建表时未声明 FOREIGN KEY，不能依赖 PRAGMA foreign_keys；
   其余父子列虽多为 ON DELETE SET NULL，显式执行一遍保证不悬空（幂等）。 */
static void null_ref(const char *tbl, const char *col, long id) {
    char sql[160];
    snprintf(sql, sizeof(sql), "UPDATE %s SET %s=NULL WHERE %s=?1", tbl, col, col);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

/* ---------- 写前校验（P0-4） ----------
   此前后端几乎不拦：空 tag、非法 IP 999.1.1.1、状态「随便写」、悬空 model/device_type/
   system/location/peer、重复端口号、端口自环、同柜同 U、空/重复楼栋名 都能写进库。
   此处按表做最小必要校验（只拦明确错的，不阻断合法写入），并统一返回中文提示。 */
static long j_long(json_object *o, const char *k) {
    json_object *v = NULL;
    if (!json_object_object_get_ex(o, k, &v) || json_object_is_type(v, json_type_null)) return 0;
    return json_object_get_int64(v);
}
static int j_has(json_object *o, const char *k) {
    json_object *v = NULL;
    return json_object_object_get_ex(o, k, &v) && !json_object_is_type(v, json_type_null);
}
static const char *j_str(json_object *o, const char *k) {
    json_object *v = NULL;
    if (!json_object_object_get_ex(o, k, &v) || !json_object_is_type(v, json_type_string)) return NULL;
    return json_object_get_string(v);
}
static int row_exists(const char *tbl, long id) {
    if (id <= 0) return 0;
    char sql[96]; snprintf(sql, sizeof(sql), "SELECT 1 FROM %s WHERE id=?1", tbl);
    sqlite3_stmt *st = NULL; int r = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) r = 1;
        sqlite3_finalize(st);
    }
    return r;
}
static int dup_in_parent(const char *tbl, const char *parent_col, long parent_id, const char *name, long exclude_id) {
    if (!name || !*name) return 0;
    /* parent_id<=0（无父/孤儿）→ 按「父为空」比同名，避免顶层重复漏检 */
    char sql[192];
    if (parent_id > 0)
        snprintf(sql, sizeof(sql), "SELECT COUNT(*) FROM %s WHERE %s=?1 AND name=?2 AND id<>?3", tbl, parent_col);
    else
        snprintf(sql, sizeof(sql), "SELECT COUNT(*) FROM %s WHERE %s IS NULL AND name=?2 AND id<>?3", tbl, parent_col);
    sqlite3_stmt *st = NULL; int n = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
        if (parent_id > 0) sqlite3_bind_int64(st, 1, parent_id);
        sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 3, exclude_id);
        if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    return n;
}
static int valid_ip(const char *s) {
    if (!s || !*s) return 1;                       /* 空 = 未填，合法 */
    /* 仅当长得像 IPv4（点分数字）才校验；IPv6/主机名等其它值不拦，避免误伤 */
    int oct = 0, cur = 0, has = 0;
    for (const char *p = s; ; p++) {
        if (*p == '.' || *p == '\0') {
            if (!has) return 0;
            if (cur > 255) return 0;
            oct++; cur = 0; has = 0;
            if (*p == '\0') break;
            if (oct >= 4) return 0;
        } else if (*p >= '0' && *p <= '9') { cur = cur * 10 + (*p - '0'); has = 1; if (cur > 255) return 0; }
        else return 1;                              /* 非纯数字点分（IPv6/主机名）→ 不拦 */
    }
    return oct == 4;
}
static int validate_asset(json_object *b, long id, char *err, size_t errlen) {
    const char *tag = j_str(b, "asset_tag");
    if (id == 0 && !j_has(b, "asset_tag")) { snprintf(err, errlen, "设备名称/资产编号必填"); return -1; }
    if (j_has(b, "asset_tag") && (!tag || !*tag)) { snprintf(err, errlen, "设备名称/资产编号不能为空"); return -1; }
    const char *ip = j_str(b, "ip_address");
    if (j_has(b, "ip_address") && !valid_ip(ip)) { snprintf(err, errlen, "IP 地址格式无效"); return -1; }
    const char *st = j_str(b, "status");
    if (j_has(b, "status") && st && *st) {
        static const char *OKS[] = {"在库","在用","维修","报废","备用","预留","损坏","空闲"};
        int f = 0; for (size_t i = 0; i < sizeof(OKS)/sizeof(OKS[0]); i++) if (strcmp(st, OKS[i]) == 0) { f = 1; break; }
        if (!f) { snprintf(err, errlen, "状态值无效"); return -1; }
    }
    struct { const char *col, *tbl; } refs[] = {
        {"system_id","systems"},{"device_type_id","device_types"},{"manufacturer_id","manufacturers"},
        {"model_id","models"},{"location_id","locations"},{"cabinet_id","cabinets"},{"parent_asset_id","assets"},
    };
    for (size_t i = 0; i < sizeof(refs)/sizeof(refs[0]); i++) {
        if (!j_has(b, refs[i].col)) continue;
        long v = j_long(b, refs[i].col);
        if (v > 0 && !row_exists(refs[i].tbl, v)) { snprintf(err, errlen, "%s 引用不存在", refs[i].col); return -1; }
    }
    long pa = j_long(b, "parent_asset_id");
    if (pa > 0 && pa == id) { snprintf(err, errlen, "设备不能放入自身"); return -1; }
    long cab = j_long(b, "cabinet_id");
    /* rack_unit 库内是 TEXT；前端可能给数字（1）也可能给字符串（"1"）。
       空/非正数一律归一成「未占 U 位」（存空串）——入柜但还没上 U，属正常业务态，不能拒绝：
       此前这里对 '' 直接报「柜内 U 位需为 1 以上的整数」，导致选了机柜、U 位留空就存不进。
       归一后写回 body，保证落库是 ''（而非数字 0/负数被 TEXT 列存成 "0"）。 */
    char rutxt[16]; rutxt[0] = 0;
    if (j_has(b, "rack_unit")) {
        const char *ru = j_str(b, "rack_unit");
        long rv = j_long(b, "rack_unit");
        /* U 位是短数字字段：长度异常（>8）视为非法输入，通过 err 返回由调用方回 400，
           避免 snprintf 截断后 atoi 仍得到正数、把 "999999999999U" 悄悄写成截断值。 */
        if (ru && strlen(ru) > 8) { snprintf(err, errlen, "U位格式不合法"); return -1; }
        if (ru) snprintf(rutxt, sizeof(rutxt), "%s", ru);       /* 字符串形式 "42" */
        else snprintf(rutxt, sizeof(rutxt), "%ld", rv);   /* 数字形式 42（j_str 只认字符串）*/
        if (atoi(rutxt) <= 0) {
            rutxt[0] = 0;
            json_object_object_add(b, "rack_unit", json_object_new_string(""));
        }
    }
    if (cab > 0 && *rutxt) {
        /* 同柜同 U 冲突：机柜内已有设备占该 U 位则拒绝（排除自身） */
        char sql[256];
        snprintf(sql, sizeof(sql),
            "SELECT COUNT(*) FROM assets WHERE cabinet_id=?1 AND rack_unit=?2 AND id<>?3");
        sqlite3_stmt *st = NULL; int n = 0;
        if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, cab);
            sqlite3_bind_text(st, 2, rutxt, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 3, id);
            if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
            sqlite3_finalize(st);
        }
        if (n > 0) { snprintf(err, errlen, "该机柜 U%s 已被占用", rutxt); return -1; }
    }
    return 0;
}
static int validate_entity(const entity_def *e, json_object *b, long id, char *err, size_t errlen) {
    const char *name = j_str(b, "name");
    if (name && !*name) { snprintf(err, errlen, "名称不能为空"); return -1; }
    if (strcmp(e->table, "buildings") == 0) {
        if (dup_in_parent("buildings", "area_id", j_long(b, "area_id"), name, id)) { snprintf(err, errlen, "该区域下已存在同名楼栋"); return -1; }
    } else if (strcmp(e->table, "floors") == 0) {
        if (dup_in_parent("floors", "building_id", j_long(b, "building_id"), name, id)) { snprintf(err, errlen, "该楼栋下已存在同名楼层"); return -1; }
    } else if (strcmp(e->table, "locations") == 0) {
        if (dup_in_parent("locations", "floor_id", j_long(b, "floor_id"), name, id)) { snprintf(err, errlen, "该楼层下已存在同名位置"); return -1; }
    } else if (strcmp(e->table, "cabinets") == 0) {
        /* 留空/0 按标准 42U 落地柜处理：前端「U数」是可选填的 num 字段，空着提交的是 0，
           此前一律报「机柜 U 数需在 1-60 之间」，导致不填 U 数就建不了柜。
           归一化写回 body，落库是 42 而不是 0（0 会把所有 U 位夹成 U1 → 同柜同 U 冲突）。 */
        long ru = j_long(b, "rack_units");
        if (j_has(b, "rack_units")) {
            if (ru < 1) { ru = 42; json_object_object_add(b, "rack_units", json_object_new_int64(ru)); }
            if (ru > 60) { snprintf(err, errlen, "机柜 U 数需在 1-60 之间"); return -1; }
        }
    } else if (strcmp(e->table, "models") == 0) {
        const char *kind = j_str(b, "kind");
        if (j_has(b, "kind") && kind && *kind && strcmp(kind,"device") && strcmp(kind,"cabinet") && strcmp(kind,"panel") && strcmp(kind,"chassis")) {
            snprintf(err, errlen, "模型类型无效"); return -1;
        }
        /* 同上：rack_height 是可选项（设备默认占 1U、机柜模型填总 U 数），空着提交 0
           不能被拒 —— 归一成 1，避免「添加模型也必须填 U」这类拦路。 */
        if (j_has(b, "rack_height") && j_long(b, "rack_height") < 1) {
            json_object_object_add(b, "rack_height", json_object_new_int64(1));
        }
    } else if (strcmp(e->table, "ports") == 0) {
        long asset = j_long(b, "asset_id");
        if (id == 0 && asset <= 0) { snprintf(err, errlen, "端口必须属于某台设备"); return -1; }
        if (asset > 0 && !row_exists("assets", asset)) { snprintf(err, errlen, "所属设备不存在"); return -1; }
        const char *pn = j_str(b, "port_number");
        if ((id == 0 || j_has(b, "port_number")) && (!pn || !*pn)) { snprintf(err, errlen, "端口号不能为空"); return -1; }
        long peer = j_long(b, "peer_asset_id"), peerPort = j_long(b, "peer_port_id");
        if (peer > 0 && peer == asset) { snprintf(err, errlen, "端口不能连到自身设备"); return -1; }
        if (peer > 0 && !row_exists("assets", peer)) { snprintf(err, errlen, "对端设备不存在"); return -1; }
        if (peerPort > 0 && !row_exists("ports", peerPort)) { snprintf(err, errlen, "对端端口不存在"); return -1; }
        /* 重复端口号（同一设备） */
        if (pn && *pn && asset > 0) {
            char sql[192]; snprintf(sql, sizeof(sql), "SELECT COUNT(*) FROM ports WHERE asset_id=?1 AND port_number=?2 AND id<>?3");
            sqlite3_stmt *st = NULL; int n = 0;
            if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, asset); sqlite3_bind_text(st, 2, pn, -1, SQLITE_TRANSIENT); sqlite3_bind_int64(st, 3, id);
                if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
                sqlite3_finalize(st);
            }
            if (n > 0) { snprintf(err, errlen, "该设备已存在端口号「%s」", pn); return -1; }
        }
    } else if (strcmp(e->table, "circuits") == 0) {
        long panel = j_long(b, "panel_asset_id");
        if (id == 0 && panel <= 0) { snprintf(err, errlen, "回路必须属于某个配电箱"); return -1; }
        if (panel > 0 && !row_exists("assets", panel)) { snprintf(err, errlen, "所属配电箱不存在"); return -1; }
        const char *cn = j_str(b, "circuit_no");
        if ((id == 0 || j_has(b, "circuit_no")) && (!cn || !*cn)) { snprintf(err, errlen, "回路号不能为空"); return -1; }
        long peer = j_long(b, "peer_asset_id");
        if (peer > 0 && peer == panel) { snprintf(err, errlen, "回路不能连到自身"); return -1; }
        if (peer > 0 && !row_exists("assets", peer)) { snprintf(err, errlen, "对端设备不存在"); return -1; }
        const char *dir = j_str(b, "peer_dir");
        if (j_has(b, "peer_dir") && dir && *dir && strcmp(dir,"up") && strcmp(dir,"down")) { snprintf(err, errlen, "对端方向无效"); return -1; }
        if (cn && *cn && panel > 0) {
            char sql[192]; snprintf(sql, sizeof(sql), "SELECT COUNT(*) FROM circuits WHERE panel_asset_id=?1 AND circuit_no=?2 AND id<>?3");
            sqlite3_stmt *st = NULL; int n = 0;
            if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, panel); sqlite3_bind_text(st, 2, cn, -1, SQLITE_TRANSIENT); sqlite3_bind_int64(st, 3, id);
                if (sqlite3_step(st) == SQLITE_ROW) n = sqlite3_column_int(st, 0);
                sqlite3_finalize(st);
            }
            if (n > 0) { snprintf(err, errlen, "该配电箱已存在回路「%s」", cn); return -1; }
        }
    } else if (strcmp(e->table, "custom_components") == 0) {
        /* 自定义组件：所属设备必须存在；关联设备（peer_asset_id）要么不填、要么存在且不是自身。
           不校验的话自环/悬空对端进不了拓扑图，详情页还会显示成「#999」。 */
        long asset = j_long(b, "asset_id");
        if (id == 0 && asset <= 0) { snprintf(err, errlen, "组件必须属于某台设备"); return -1; }
        if (asset > 0 && !row_exists("assets", asset)) { snprintf(err, errlen, "所属设备不存在"); return -1; }
        if (id == 0) {
            const char *nm = j_str(b, "name");
            if (!nm || !*nm) { snprintf(err, errlen, "组件名不能为空"); return -1; }
        }
        long peer = j_long(b, "peer_asset_id");
        /* PUT 常只改个别字段（如只改 peer_asset_id）：asset_id 不在 body 里，
           自环判定要按库里已存的归属来比，否则「关联到自身设备」拦不住。 */
        if (peer > 0 && asset <= 0 && id > 0) {
            json_object *cur = entity_get(e, id);
            if (cur) { asset = j_long(cur, "asset_id"); json_object_put(cur); }
        }
        if (peer > 0 && peer == asset) { snprintf(err, errlen, "组件不能关联到自身设备"); return -1; }
        if (peer > 0 && !row_exists("assets", peer)) { snprintf(err, errlen, "关联设备不存在"); return -1; }
    }
    return 0;
}

/* ---------- generic reference-table handlers ---------- */

/* 对端端口号 → peer_port_id：无 peer_port_id 时，按对端设备+端口号自动查/建。
   返回 0 表示无需处理；>0 表示已解析出对端端口 id 并写回 body。 */
static long resolve_peer_port(json_object *body) {
    json_object *pnv = NULL, *pav = NULL, *ppiv = NULL;
    if (!json_object_object_get_ex(body, "peer_port_number", &pnv)) return 0;
    if (!json_object_is_type(pnv, json_type_string)) return 0;
    const char *pno = json_object_get_string(pnv);
    if (!pno || !*pno) return 0;
    long peer_asset = 0;
    if (json_object_object_get_ex(body, "peer_asset_id", &pav)) peer_asset = json_object_get_int64(pav);
    if (peer_asset <= 0) return 0;
    /* 已显式指定 peer_port_id 则不干预 */
    if (json_object_object_get_ex(body, "peer_port_id", &ppiv) && json_object_get_int64(ppiv) > 0) return 0;
    /* 本端介质：光纤链路两端都应是光口，自动创建的对端端口沿用本端 link_type
       （body 未填时 db_ports_ensure_peer 回落「电口」，随后由 ports_after_save 按本端口纠正）。 */
    const char *lt = NULL;
    json_object *ltv = NULL;
    if (json_object_object_get_ex(body, "link_type", &ltv)) lt = json_object_get_string(ltv);
    long pid = db_ports_ensure_peer(peer_asset, pno, lt);
    if (pid > 0) json_object_object_add(body, "peer_port_id", json_object_new_int64(pid));
    return pid;
}
/* 对端回路号 → peer_circuit_id：与 resolve_peer_port 一致，配电箱回路复用端口逻辑。 */
static long resolve_peer_circuit(json_object *body) {
    json_object *cnv = NULL, *pav = NULL, *ppiv = NULL;
    if (!json_object_object_get_ex(body, "peer_circuit_number", &cnv)) return 0;
    if (!json_object_is_type(cnv, json_type_string)) return 0;
    const char *cno = json_object_get_string(cnv);
    if (!cno || !*cno) return 0;
    long peer_asset = 0;
    if (json_object_object_get_ex(body, "peer_asset_id", &pav)) peer_asset = json_object_get_int64(pav);
    if (peer_asset <= 0) return 0;
    if (json_object_object_get_ex(body, "peer_circuit_id", &ppiv) && json_object_get_int64(ppiv) > 0) return 0;
    long cid = db_circuits_ensure_peer(peer_asset, cno);
    if (cid > 0) json_object_object_add(body, "peer_circuit_id", json_object_new_int64(cid));
    return cid;
}
static void handle_entity(struct mg_connection *c, struct mg_http_message *hm,
                          const entity_def *e) {
    struct mg_str cap[2];
    /* single-item path: /api/<entity>/<id> (pattern built from e->table so any
       entity matches — a hard-coded list here once missed power_feeds and made
       DELETE return 405). */
    char pat[64];
    snprintf(pat, sizeof(pat), "/api/%s/*", e->table);
    if (mg_match(hm->uri, mg_str(pat), cap)) {
        long id = strtol(cap[0].buf ? cap[0].buf : "0", NULL, 10);
        if (id <= 0) { send_error(c, 400, "invalid id"); return; }
        if (is_method(hm, "GET")) {
            json_object *o = strcmp(e->table, "ports") == 0 ? port_get_full(id) : entity_get(e, id);
            if (!o) send_error(c, 404, "not found");
            else send_ok(c, o);
        } else if (is_method(hm, "PUT")) {
            json_object *body = parse_body(hm);
            if (!body) { send_error(c, 400, "invalid json body"); return; }
            char err[256] = "";
            if (validate_entity(e, body, id, err, sizeof(err)) != 0) { send_error(c, 400, err); json_object_put(body); return; }
            /* peer id + IP are still needed for the camera/device IP record;
               all stock bookkeeping has been removed in V2. */
            long new_peer = 0;
            char peer_ip[128] = "";
            if (strcmp(e->table, "ports") == 0) {
                json_object *pv = NULL;
                if (json_object_object_get_ex(body, "peer_asset_id", &pv))
                    new_peer = json_object_get_int64(pv);
                json_object *ipv = NULL;
                if (json_object_object_get_ex(body, "peer_ip", &ipv)) {
                    if (json_object_is_type(ipv, json_type_string)) {
                        const char *ip = json_object_get_string(ipv);
                        snprintf(peer_ip, sizeof(peer_ip), "%s", ip ? ip : "");
                    }
                }
            }
            /* one transaction: row update + peer mirror cleanup / spec fill must land together */
            if (!tx_begin(c)) { json_object_put(body); return; }
            if (strcmp(e->table, "ports") == 0) resolve_peer_port(body);
            if (strcmp(e->table, "circuits") == 0) resolve_peer_circuit(body);
            int urc = entity_update(e, id, body, err, sizeof(err));
            if (urc != 0) {
                db_rollback();
                /* urc==-2 表示 id 不存在（0 行受影响）→ 回 404；其余是业务错误 → 400 */
                send_error(c, urc == -2 ? 404 : 400, err); json_object_put(body); return;
            }
            json_object_put(body);
            if (strcmp(e->table, "ports") == 0) {
                /* record the peer device IP whenever supplied (摄像头上线 IP) */
                if (new_peer > 0 && *peer_ip) asset_set_ip(new_peer, peer_ip);
                ports_after_save(id);   /* 双向端口镜像 + 旧对端清理 */
            }
            if (strcmp(e->table, "circuits") == 0) circuits_after_save(id);   /* 回路双向镜像 */
            db_commit();
            send_ok(c, entity_get(e, id));
        } else if (is_method(hm, "DELETE")) {
            char err[256] = "";
            /* one transaction: row delete + dangling-ref cleanup must land together */
            if (!tx_begin(c)) return;
            /* 删端口前先清对端镜像：任何指向本端口的端口解除关联（M5 修复） */
            if (strcmp(e->table, "ports") == 0) {
                sqlite3_stmt *pst = NULL;
                if (sqlite3_prepare_v2(g_db,
                    "UPDATE ports SET peer_asset_id=NULL, peer_port_id=NULL, connected_to='',"
                    " updated_at=datetime('now','localtime') WHERE peer_port_id=?1",
                    -1, &pst, NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(pst, 1, id);
                    sqlite3_step(pst);
                    sqlite3_finalize(pst);
                }
            }
            /* 删回路前同样清对端镜像（回路逻辑与端口一致） */
            if (strcmp(e->table, "circuits") == 0) {
                sqlite3_stmt *cst = NULL;
                if (sqlite3_prepare_v2(g_db,
                    "UPDATE circuits SET peer_asset_id=NULL, peer_circuit_id=NULL,"
                    " updated_at=datetime('now','localtime') WHERE peer_circuit_id=?1",
                    -1, &cst, NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(cst, 1, id);
                    sqlite3_step(cst);
                    sqlite3_finalize(cst);
                }
            }
            int erc = entity_delete(e, id, err, sizeof(err));
            if (erc != 0) {
                db_rollback();
                send_error(c, erc == -2 ? 404 : 400, err); return;
            }
            /* 父实体删除 → 解除子引用（assets 无 FK，全靠显式清理；否则删型号/分类/厂家/系统
               后设备仍指向已删行，悬空引用，线上已出现过）。 */
            if (strcmp(e->table, "models") == 0) null_ref("assets", "model_id", id);
            else if (strcmp(e->table, "device_types") == 0) {
                null_ref("assets", "device_type_id", id);
                null_ref("models", "device_type_id", id);
            } else if (strcmp(e->table, "manufacturers") == 0) {
                null_ref("assets", "manufacturer_id", id);
                null_ref("models", "manufacturer_id", id);
                null_ref("device_types", "manufacturer_id", id);   /* ensure_column 补列，无 FK，须显式清 */
            } else if (strcmp(e->table, "systems") == 0) {
                null_ref("assets", "system_id", id);
                null_ref("device_types", "system_id", id);
                null_ref("cabinets", "system_id", id);             /* 机柜 system_id 同样无 FK */
            } else if (strcmp(e->table, "locations") == 0) {
                null_ref("assets", "location_id", id);
                null_ref("cabinets", "location_id", id);
            } else if (strcmp(e->table, "buildings") == 0) null_ref("floors", "building_id", id);
            else if (strcmp(e->table, "floors") == 0) null_ref("locations", "floor_id", id);
            else if (strcmp(e->table, "areas") == 0) null_ref("buildings", "area_id", id);
            else if (strcmp(e->table, "projects") == 0) null_ref("areas", "project_id", id);
            /* cabinet gone -> detach its devices so they don't dangle (back to "not in a cabinet") */
            if (strcmp(e->table, "cabinets") == 0) assets_clear_cabinet(id);
            db_commit();
            send_ok(c, json_object_new_object());
        } else {
            send_error(c, 405, "method not allowed");
        }
        return;
    }

    /* collection */
    if (is_method(hm, "GET")) {
        if (strcmp(e->table, "ports") == 0) {
            char buf[32];
            long aid = 0;
            if (mg_http_get_var(&hm->query, "asset_id", buf, sizeof(buf)) > 0)
                aid = strtol(buf, NULL, 10);
            /* asset_id 缺省 = 全部端口（全局端口管理页 G5）；带 asset_id 行为不变 */
            send_ok(c, ports_list(aid > 0 ? aid : -1));
        } else {
            /* cascade filters for hierarchical / classified lookups */
            struct { const char *tbl, *col, *qkey; } fm[] = {
                {"floors","building_id","building_id"},
                {"locations","floor_id","floor_id"},
                {"device_types","system_id","system_id"},
                {"door_terminals","asset_id","asset_id"},
                {"device_types","manufacturer_id","manufacturer_id"},
                {"models","device_type_id","device_type_id"},
                {"models","manufacturer_id","manufacturer_id"},
                {"cabinets","location_id","location_id"},
                {"disks","asset_id","asset_id"},
                {"zone_terminals","asset_id","asset_id"},
                {"ccd_modules","asset_id","asset_id"},
                {"sensors","asset_id","asset_id"},
                {"custom_components","asset_id","asset_id"},
                {"custom_components","peer_asset_id","peer_asset_id"},
                {"circuits","panel_asset_id","panel_asset_id"},
                {"sfp_modules","asset_id","asset_id"},
            };
            char where[256] = "";
            int nw = 0;
            for (size_t k = 0; k < sizeof(fm)/sizeof(fm[0]); k++) {
                if (strcmp(fm[k].tbl, e->table) != 0) continue;
                char buf[32];
                long v = 0;
                if (mg_http_get_var(&hm->query, fm[k].qkey, buf, sizeof(buf)) > 0)
                    v = strtol(buf, NULL, 10);
                if (v > 0) {
                    char part[96];
                    snprintf(part, sizeof(part), "%s%s.%s=%ld", nw ? " AND " : " WHERE ", e->table, fm[k].col, v);
                    strncat(where, part, sizeof(where)-strlen(where)-1);
                    nw = 1;
                }
            }
            send_ok(c, entity_list(e, where));
        }
    } else if (is_method(hm, "POST")) {
        json_object *body = parse_body(hm);
        if (!body) { send_error(c, 400, "invalid json body"); return; }
        long newid = 0;
        char err[256] = "";
        if (validate_entity(e, body, 0, err, sizeof(err)) != 0) { send_error(c, 400, err); json_object_put(body); return; }
        /* 写流程纳入事务：resolve_peer_port 会先插对端端口，随后 insert 失败时
           该端口无人回收；整个 POST 要么全成要么全回滚。 */
        if (!tx_begin(c)) { json_object_put(body); return; }
        if (strcmp(e->table, "ports") == 0) resolve_peer_port(body);
        if (strcmp(e->table, "circuits") == 0) resolve_peer_circuit(body);
        if (entity_insert(e, body, &newid, err, sizeof(err)) != 0) {
            db_rollback(); send_error(c, 400, err); json_object_put(body); return;
        }
        if (strcmp(e->table, "circuits") == 0) circuits_after_save(newid);   /* 回路双向镜像 */
        if (strcmp(e->table, "ports") == 0) {
            ports_after_save(newid);   /* 双向端口镜像 + 旧对端清理 */
            /* record the camera/device IP when supplied (no stock bookkeeping in V2) */
            json_object *pv = NULL;
            long peer = 0;
            if (json_object_object_get_ex(body, "peer_asset_id", &pv))
                peer = json_object_get_int64(pv);
            if (peer > 0) {
                json_object *ipv = NULL;
                if (json_object_object_get_ex(body, "peer_ip", &ipv)) {
                    const char *ip = json_object_get_string(ipv);
                    if (ip && *ip) asset_set_ip(peer, ip);
                }
            }
        }
        if (strcmp(e->table, "cabinets") == 0) {
            /* V3：机柜不再由 cabinet_specs 自动填 U 数（规格模板已删），
               rack_units 由用户直接填写。 */
        }
        json_object *body2 = entity_get(e, newid);
        db_commit();
        json_object_put(body);
        send_ok(c, body2);
    } else {
        send_error(c, 405, "method not allowed");
    }
}

/* ---------- assets ---------- */

static void handle_assets(struct mg_connection *c, struct mg_http_message *hm) {
    struct mg_str cap[2];
    if (mg_match(hm->uri, mg_str("/api/assets/*"), cap)) {
        long id = strtol(cap[0].buf ? cap[0].buf : "0", NULL, 10);
        if (id <= 0) { send_error(c, 400, "invalid id"); return; }
        if (is_method(hm, "GET")) {
            json_object *o = assets_get(id);
            if (!o) send_error(c, 404, "not found");
            else send_ok(c, o);
        } else if (is_method(hm, "PUT")) {
            json_object *body = parse_body(hm);
            if (!body) { send_error(c, 400, "invalid json body"); return; }
            char err[256] = "";
            if (validate_asset(body, id, err, sizeof(err)) != 0) { send_error(c, 400, err); json_object_put(body); return; }
            /* 资产编辑纳入事务：assets_update 后还会 assets_ensure_doors 补组件，
               失败时不能留「资产已改、组件没补齐」半态。 */
            if (!tx_begin(c)) { json_object_put(body); return; }
            int urc = assets_update(id, body, err, sizeof(err));
            if (urc != 0) { db_rollback(); json_object_put(body); send_error(c, urc == -2 ? 404 : 400, err); return; }
            json_object *o = assets_get(id);
            db_commit();
            json_object_put(body);
            send_ok(c, o);
        } else if (is_method(hm, "DELETE")) {
            char err[256] = "";
            if (!tx_begin(c)) return;
            int erc = assets_delete(id, err, sizeof(err));
            if (erc != 0) {
                db_rollback();
                send_error(c, erc == -2 ? 404 : 400, err); return;
            }
            db_commit();
            send_ok(c, json_object_new_object());
        } else {
            send_error(c, 405, "method not allowed");
        }
        return;
    }

    if (is_method(hm, "GET")) {
        json_object *err = NULL;
        json_object *arr = assets_list(&hm->query, &err);
        if (err) {
            /* err 是 {"error":"<msg>"} 对象：取子字段，避免 get_string 再序列化导致二次包裹 */
            json_object *msg = NULL;
            const char *s = (json_object_object_get_ex(err, "error", &msg) && msg) ? json_object_get_string(msg) : "查询失败";
            send_error(c, 500, s); json_object_put(err); json_object_put(arr); return;
        }
        send_ok(c, arr);
    } else if (is_method(hm, "POST")) {
        json_object *body = parse_body(hm);
        if (!body) { send_error(c, 400, "invalid json body"); return; }
        long newid = 0;
        char err[256] = "";
        if (validate_asset(body, 0, err, sizeof(err)) != 0) { send_error(c, 400, err); json_object_put(body); return; }
        /* 资产 + 端口生成 + 门端子 一体事务（S10 修复） */
        if (!tx_begin(c)) { json_object_put(body); return; }
        if (assets_insert(body, &newid, err, sizeof(err)) != 0) {
            db_rollback(); send_error(c, 400, err); json_object_put(body); return;
        }
        /* auto-generate ports from the selected model (gen_ports = count, gen_sfp = optical) */
        /* 端口模板独立判断：模型带 port_template 即可生成分组端口（含上联 role=up），无需 gen_ports */
        json_object *gt = NULL;
        const char *tpl = NULL;
        char tplbuf[4096];
        if (json_object_object_get_ex(body, "gen_ports_template", &gt))
            tpl = json_object_get_string(gt);
        if (tpl && *tpl) {
            if (assets_gen_ports_template(newid, tpl) < 0) {
                db_rollback(); send_error(c, 400, "端口模板生成失败"); json_object_put(body); return;
            }
        } else {
            int n = 0, sfp = 0, fromModel = 0;
            json_object *gp = NULL;
            if (json_object_object_get_ex(body, "gen_ports", &gp)) {
                n = (int)json_object_get_int64(gp);
                json_object *gs = NULL;
                if (json_object_object_get_ex(body, "gen_sfp", &gs)) sfp = (int)json_object_get_int64(gs);
            }
            /* 请求里没给端口数 → 回退模型自带配置：
               交换机的「下行/上行 光/电口」存成模型 port_template；旧模型是 port_count/sfp_ports。
               否则「只选模型、没手填端口数」的接口录入（API/导入/脚本）就建不出端口。 */
            long mid = j_long(body, "model_id");
            if (!tpl && n <= 0 && mid > 0) {
                sqlite3_stmt *st = NULL;
                if (sqlite3_prepare_v2(g_db,
                    "SELECT port_template, port_count, sfp_ports FROM models WHERE id=?1", -1, &st,
                     NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(st, 1, mid);
                    if (sqlite3_step(st) == SQLITE_ROW) {
                        const unsigned char *mt = sqlite3_column_text(st, 0);
                        /* port_template 默认为空串 ''（非 NULL）：sqlite3_column_text 对空串也返回
                           非空指针，旧写法 if(mt) 会把空串当有效模板，fromModel=1 但 tplbuf 为空 →
                           下面两个生成分支都不成立 → 旧式 port_count 模型建不出端口。
                           改为仅在非空串时才走模板；否则回退 port_count/sfp_ports。 */
                        if (mt && *mt) { snprintf(tplbuf, sizeof(tplbuf), "%s", (const char *)mt); fromModel = 1; }
                        else {
                            n = (int)sqlite3_column_int(st, 1);
                            sfp = (int)sqlite3_column_int(st, 2);
                            if (n > 0) fromModel = 1;
                        }
                    }
                    sqlite3_finalize(st);
                }
            }
            if (fromModel && *tplbuf) {
                if (assets_gen_ports_template(newid, tplbuf) < 0) {
                    db_rollback(); send_error(c, 400, "端口模板生成失败"); json_object_put(body); return;
                }
            } else if (n > 0) {
                if (assets_gen_ports(newid, n, sfp) < 0) {
                    db_rollback(); send_error(c, 400, "端口生成失败"); json_object_put(body); return;
                }
            }
        }
        /* 门禁控制器：模板参数 door_count>0 时自动生成对应数量的门端子 */
        json_object *pvv = NULL;
        if (json_object_object_get_ex(body, "params", &pvv) && json_object_is_type(pvv, json_type_string)) {
            const char *ps = json_object_get_string(pvv);
            if (ps && *ps) {
                json_object *po = json_tokener_parse(ps);
                if (po) {
                    json_object *dc = NULL;
                    if (json_object_object_get_ex(po, "door_count", &dc)) {
                        int dn = (int)json_object_get_int64(dc);
                        if (dn > 0 && dn <= 64) {
                            if (doors_gen(newid, dn) < 0) {
                                json_object_put(po);
                                db_rollback(); send_error(c, 400, "门端子生成失败"); json_object_put(body); return;
                            }
                        }
                    }
                    json_object_put(po);
                }
            }
        }
        /* 组件实例参数：添加资产时按模型声明的组件数量逐实例填参数
           （门位置/防区名/传感器位置/自定义组件参数），按 type+序号 写入组件子表。
           gen_component_params = JSON [{"type":"door_terminal","n":1,"params":"1楼大门"}, ...]
           组件实例本身由 assets_ensure_doors 按模型 components 生成；仅新增资产时处理，同事务。 */
        {
            json_object *gcv = NULL;
            if (json_object_object_get_ex(body, "gen_component_params", &gcv) &&
                json_object_is_type(gcv, json_type_string)) {
                const char *cs = json_object_get_string(gcv);
                if (cs && *cs) {
                    if (assets_apply_component_params(newid, cs) < 0) {
                        db_rollback(); send_error(c, 400, "组件实例参数写入失败");
                        json_object_put(body); return;
                    }
                }
            }
        }
        db_commit();
        json_object_put(body);
        send_ok(c, assets_get(newid));
    } else {
        send_error(c, 405, "method not allowed");
    }
}

static void handle_stats(struct mg_connection *c) {
    send_ok(c, assets_stats());
}

static void handle_export(struct mg_connection *c) {
    char *csv = assets_export_csv();
    if (!csv) { send_error(c, 500, "export failed"); return; }
    mg_http_reply(c, 200,
                  "Content-Type: text/csv; charset=utf-8\r\n"
                  "Content-Disposition: attachment; filename=\"assets.csv\"\r\n"
                  "Cache-Control: no-cache\r\n",
                  "%s", csv);
    free(csv);
}

/* ---------- backup / restore ---------- */

/* GET /api/backup -> consistent snapshot of the whole db as a download */
/* /api/import.csv - 设备清单 CSV 批量导入。
   body 为 CSV 文本（Excel 另存为 CSV，或 tools/xlsx_to_csv.py 生成）。
   与 /api/export.csv 对称：导出给下游看，导入从上游表格灌入。 */
static void handle_import_csv(struct mg_connection *c, struct mg_http_message *hm) {
    json_object *out = NULL;
    char err[256];
    int rc = csv_import(hm->body.buf, hm->body.len, &out, err, sizeof(err));
    if (rc != 0) {
        json_object_put(out);
        /* -2 = db_begin 拿写锁失败（并发写）：回 503 让客户端重试，不能当普通 400 */
        if (rc == -2) send_error(c, 503, err[0] ? err : "数据库忙，请重试");
        else send_error(c, 400, err[0] ? err : "导入失败");
        return;
    }
    send_ok(c, out);
}

static void handle_backup(struct mg_connection *c) {
    const char *base = db_path();
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.bak-tmp", base);
    if (db_backup(tmp) != 0) { send_error(c, 500, "backup failed"); return; }
    FILE *f = fopen(tmp, "rb");
    if (!f) { send_error(c, 500, "cannot read backup"); return; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); unlink(tmp); send_error(c, 500, "empty backup"); return; }
    char *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); unlink(tmp); send_error(c, 500, "out of memory"); return; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    unlink(tmp);
    if (rd != (size_t)sz) { free(buf); send_error(c, 500, "read failed"); return; }
    char date[24] = "";
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(date, sizeof(date), "%Y%m%d-%H%M", &tmv);
    char disp[160];
    snprintf(disp, sizeof(disp),
             "Content-Disposition: attachment; filename=\"asset-ledger-%s.db\"\r\n", date);
    mg_printf(c,
              "HTTP/1.1 200 OK\r\n"
              "Content-Type: application/octet-stream\r\n"
              "Content-Length: %ld\r\n"
              "%s"
              "Cache-Control: no-cache\r\n"
              "Connection: close\r\n\r\n",
              sz, disp);
    mg_send(c, buf, rd);
    free(buf);
}

/* 恢复上限须 < mongoose 单连接接收缓冲（MG_MAX_RECV_SIZE=3MiB）：
   超过则 body 永远收不完整（挂起），上限形同虚设。2MiB 保证完整接收 + 提前拒绝。 */
#define MAX_RESTORE (2u * 1024u * 1024u)   /* uploaded db cap (low-memory target) */

/* POST /api/restore - body is the raw sqlite file.
   Validates (header + quick_check + required tables) BEFORE touching the live
   db, then swaps files; any failure after the swap rolls back to .prev. */
static void handle_restore(struct mg_connection *c, struct mg_http_message *hm) {
    if (!is_method(hm, "POST")) { send_error(c, 405, "method not allowed"); return; }
    /* Content-Length 前置检查：超过缓冲上限立即 413，避免 mongoose 挂起等 body */
    size_t clen = 0;
    struct mg_str *cl = mg_http_get_header(hm, "Content-Length");
    if (cl && cl->len) clen = (size_t)strtoull(cl->buf, NULL, 10);
    if (clen > MAX_RESTORE) { send_error(c, 413, "备份文件过大（上限 2MiB）"); return; }
    size_t n = hm->body.len;
    if (n < 512 || n > MAX_RESTORE) { send_error(c, 400, "备份文件大小无效"); return; }
    if (memcmp(hm->body.buf, "SQLite format 3", 15) != 0) {
        send_error(c, 400, "不是有效的 SQLite 数据库文件"); return;
    }
    const char *base = db_path();
    char incoming[600], prev[600], wal[600], shm[600];
    snprintf(incoming, sizeof(incoming), "%s.incoming", base);
    snprintf(prev, sizeof(prev), "%s.prev", base);
    snprintf(wal, sizeof(wal), "%s-wal", base);
    snprintf(shm, sizeof(shm), "%s-shm", base);

    FILE *f = fopen(incoming, "wb");
    if (!f) { send_error(c, 500, "无法写入临时文件"); return; }
    size_t w = fwrite(hm->body.buf, 1, n, f);
    fclose(f);
    if (w != n) { unlink(incoming); send_error(c, 500, "写入临时文件失败"); return; }

    /* --- validate the upload while the live db is still untouched --- */
    sqlite3 *v = NULL;
    int ok = 0;
    if (sqlite3_open(incoming, &v) == SQLITE_OK) {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(v, "PRAGMA quick_check", -1, &st, NULL) == SQLITE_OK) {
            if (sqlite3_step(st) == SQLITE_ROW) {
                const unsigned char *t = sqlite3_column_text(st, 0);
                ok = (t && strcmp((const char *)t, "ok") == 0);
            }
            sqlite3_finalize(st);
        }
        if (ok) {   /* must contain this application's core tables */
            ok = 0;
            if (sqlite3_prepare_v2(v,
                    "SELECT count(*) FROM sqlite_master WHERE type='table'"
                    " AND name IN ('assets','systems','ports')",
                    -1, &st, NULL) == SQLITE_OK) {
                if (sqlite3_step(st) == SQLITE_ROW) ok = (sqlite3_column_int(st, 0) == 3);
                sqlite3_finalize(st);
            }
        }
        sqlite3_close(v);
    }
    if (!ok) {
        unlink(incoming);
        send_error(c, 400, "备份文件校验失败（损坏或非本系统数据库）");
        return;
    }

    /* --- swap: close live db, keep old as .prev, move incoming into place --- */
    sqlite3_exec(g_db, "PRAGMA wal_checkpoint(TRUNCATE)", NULL, NULL, NULL);  /* S11：先落盘 WAL，避免 .prev 丢最近提交 */
    db_close();
    unlink(prev);
    rename(base, prev);                     /* old -> .prev (best effort) */
    unlink(wal);                            /* stale WAL/SHM must not replay */
    unlink(shm);
    if (rename(incoming, base) != 0) {
        rename(prev, base);                 /* put old back */
        if (db_open(base) == 0) db_migrate();
        send_error(c, 500, "替换数据库文件失败"); return;
    }
    if (db_open(base) != 0 || db_migrate() != 0) {
        unlink(base);                       /* rollback to previous db */
        rename(prev, base);
        if (db_open(base) != 0) {
            /* 回滚也打不开：服务已无有效连接，明确报错而非悬空 */
            send_error(c, 500, "恢复失败且无法重开数据库，请手动检查");
            return;
        }
        db_migrate();
        send_error(c, 500, "恢复失败，已回滚到原数据库"); return;
    }
    json_object *o = json_object_new_object();
    json_object_object_add(o, "ok", json_object_new_boolean(1));
    json_object_object_add(o, "bytes", json_object_new_int64((long long)n));
    send_ok(c, o);
}

/* POST /api/reset_all - 清空全部业务表（保留表结构，含 9 张在用表） */
static void handle_reset_all(struct mg_connection *c) {
    /* 清全部业务表：此前漏了 projects/areas（清空后仍残留「泰华」「南区」），
       且 AUTOINCREMENT 不重置 → 新数据 id 从旧最大值+1 继续，用户以为没清干净。 */
    static const char *TABLES[] = {
        "assets", "door_terminals", "ports", "circuits", "sfp_modules",
        "disks", "zone_terminals", "ccd_modules", "sensors", "custom_components",
        "models", "device_types", "manufacturers", "cabinets",
        "locations", "floors", "buildings", "areas", "projects", "systems",
    };
    /* db_begin 失败必须中止：否则各 DELETE 逐条自动提交，回滚无效 → 部分清空。 */
    if (!tx_begin(c)) return;
    for (size_t i = 0; i < sizeof(TABLES)/sizeof(TABLES[0]); i++) {
        char sql[128];
        snprintf(sql, sizeof(sql), "DELETE FROM %s", TABLES[i]);
        sqlite3_exec(g_db, sql, NULL, NULL, NULL);
    }
    /* 归零自增：与「清空」语义一致（否则旧 id 仍占位，且与导出/导入对不上） */
    sqlite3_exec(g_db, "DELETE FROM sqlite_sequence", NULL, NULL, NULL);
    db_commit();
    json_object *o = json_object_new_object();
    json_object_object_add(o, "ok", json_object_new_boolean(1));
    send_ok(c, o);
}

/* ---------- top-level router ---------- */

/* GET /api/health - 健康检查：DB 可读 + build id/uptime。只 SELECT 1，失败回 5xx。 */
static void handle_health(struct mg_connection *c) {
    sqlite3_stmt *st = NULL;
    int ok = sqlite3_prepare_v2(g_db, "SELECT 1", -1, &st, NULL) == SQLITE_OK
          && sqlite3_step(st) == SQLITE_ROW;
    if (st) sqlite3_finalize(st);
    json_object *o = json_object_new_object();
    json_object_object_add(o, "ok", json_object_new_boolean(ok));
    /* 构建号用运行时从 app.js 提取的（与 ?v= 指纹同源），不用 -DBUILD_ID 宏：
       make 不跟踪 CFLAGS 变化，宏滞后于实际版本（曾长期显示旧 build）。 */
    const char *bid = app_build_id();
    if (bid && bid[0]) json_object_object_add(o, "build", json_object_new_string(bid));
    send_json(c, ok ? 200 : 503, o);
    json_object_put(o);
}

void api_handle(struct mg_connection *c, struct mg_http_message *hm) {
    /* /api/health */
    if (mg_match(hm->uri, mg_str("/api/health"), NULL)) {
        if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
        handle_health(c);
        return;
    }
    /* /api/stats */
    if (mg_match(hm->uri, mg_str("/api/stats"), NULL)) {
        if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
        handle_stats(c);
        return;
    }
    /* /api/export.csv */
    if (mg_match(hm->uri, mg_str("/api/export.csv"), NULL)) {
        if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
        handle_export(c);
        return;
    }
    /* /api/import.csv - 设备清单 CSV 批量导入 */
    if (mg_match(hm->uri, mg_str("/api/import.csv"), NULL)) {
        if (!is_method(hm, "POST")) { send_error(c, 405, "method not allowed"); return; }
        handle_import_csv(c, hm);
        return;
    }
    /* /api/backup - download a consistent snapshot of the db */
    if (mg_match(hm->uri, mg_str("/api/backup"), NULL)) {
        if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
        handle_backup(c);
        return;
    }
    /* /api/restore - upload a db file to replace the live one */
    if (mg_match(hm->uri, mg_str("/api/restore"), NULL)) {
        handle_restore(c, hm);
        return;
    }
    /* /api/search - 全局模糊搜索（资产/机柜/端口） */
    if (mg_match(hm->uri, mg_str("/api/search"), NULL)) {
        if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
        char buf[1024], lb[16];
        int limit = 200;
        if (mg_http_get_var(&hm->query, "q", buf, sizeof(buf)) <= 0 || !*buf) {
            send_error(c, 400, "q required"); return;
        }
        if (mg_http_get_var(&hm->query, "limit", lb, sizeof(lb)) > 0) limit = atoi(lb);
        send_ok(c, search_all(buf, limit));
        return;
    }
    /* /api/assets... */
    if (mg_match(hm->uri, mg_str("/api/assets"), NULL) ||
        mg_match(hm->uri, mg_str("/api/assets/*"), NULL)) {
        handle_assets(c, hm);
        return;
    }
    /* /api/reset_all - V2 上线后一次性清空业务表 */
    if (mg_match(hm->uri, mg_str("/api/reset_all"), NULL)) {
        if (!is_method(hm, "POST")) { send_error(c, 405, "method not allowed"); return; }
        handle_reset_all(c);
        return;
    }
    /* /api/topology/full —— 全网拓扑（导航直接进拓扑图：所有设备+链路） */
    if (mg_match(hm->uri, mg_str("/api/topology/full"), NULL)) {
        if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
        send_ok(c, topology_full());
        return;
    }
    /* /api/ports/:id/trace —— 多跳全链路追踪（G6）。
       必须放在下面的通用 /api/<seg> 通配之前，否则会被当成 ports/<id> 的 GET */
    {
        struct mg_str cap[2];
        if (mg_match(hm->uri, mg_str("/api/ports/*/trace"), cap)) {
            if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
            long pid = atol(cap[0].buf ? cap[0].buf : "0");
            if (pid <= 0) { send_error(c, 400, "invalid port id"); return; }
            send_ok(c, ports_trace(pid));
            return;
        }
    }
    /* /api/circuits/:id/trace —— 配电拓扑多跳追踪（点回路，与点端口同构）。 */
    {
        struct mg_str cap[2];
        if (mg_match(hm->uri, mg_str("/api/circuits/*/trace"), cap)) {
            if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
            long cid = atol(cap[0].buf ? cap[0].buf : "0");
            if (cid <= 0) { send_error(c, 400, "invalid circuit id"); return; }
            send_ok(c, circuits_trace(cid));
            return;
        }
    }
    /* /api/custom_components/:id/trace —— 自定义组件关联链路（peer_asset_id 组成设备关联图），
       与端口/回路 trace 同构，前端 renderChain 直接渲染。 */
    {
        struct mg_str cap[2];
        if (mg_match(hm->uri, mg_str("/api/custom_components/*/trace"), cap)) {
            if (!is_method(hm, "GET")) { send_error(c, 405, "method not allowed"); return; }
            long cpid = atol(cap[0].buf ? cap[0].buf : "0");
            if (cpid <= 0) { send_error(c, 400, "invalid component id"); return; }
            send_ok(c, components_trace(cpid));
            return;
        }
    }
    /* reference tables */
    /* reference tables 路由白名单：必须与 db.c 的 ENTITIES 表名保持一致，
       新增实体两边都要加，否则 /api/<table> 返回 404 not found。 */
    const char *segs[] = {"projects","areas","device_types","manufacturers","locations","cabinets","models","door_terminals","buildings","floors","systems","ports","disks","zone_terminals","ccd_modules","sensors","circuits","sfp_modules","custom_components",};
    for (size_t i = 0; i < sizeof(segs)/sizeof(segs[0]); i++) {
        char pat[64], pat2[64];
        snprintf(pat, sizeof(pat), "/api/%s", segs[i]);
        snprintf(pat2, sizeof(pat2), "/api/%s/*", segs[i]);
        if (mg_match(hm->uri, mg_str(pat), NULL) || mg_match(hm->uri, mg_str(pat2), NULL)) {
            const entity_def *e = entity_find(segs[i]);
            if (e) handle_entity(c, hm, e);
            else send_error(c, 404, "unknown entity");
            return;
        }
    }
    send_error(c, 404, "not found");
}
