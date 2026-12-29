/* ============================================================
 * CSV 导入 —— 把「设备清单」表格批量灌入台账与系统结构
 *
 * 为什么需要：数据实际存在于 Excel（IP 地址规划 / 报价清单），
 * 而系统此前只能逐条手工录入，194 台设备无法落地。
 *
 * 格式（表头顺序无关，按表头名匹配，见 hdr_map）：
 *   系统,楼栋,楼层,位置,设备分类,厂家,型号,设备名称,IP地址,状态,备注
 *
 * 语义：
 *   1. 层级字段不存在则自动创建（系统/楼栋/楼层/位置/分类/厂家/型号）
 *      —— 用户不必先建系统再建楼栋再录设备，表格一行即一条完整链路
 *   2. 「系统」有值而「设备名称」为空 → 系统声明行，只建系统（空系统也要有结构）
 *   3. 资产按 asset_tag 去重：已存在则更新字段，不新增（可重复导入同一份表格）
 *   4. 单事务：任一行失败整体回滚，避免半态数据
 * ============================================================ */
#include "app.h"
#include <ctype.h>

#define IMP_MAXF   24      /* 最大列数 */
#define IMP_FLDSZ  512     /* 单字段缓冲 */
#define IMP_MAXLEN (256u * 1024u)  /* CSV 体积上限（低内存目标） */
#define IMP_MAXROWS 5000

typedef struct { char buf[IMP_FLDSZ]; int n; } imp_f;

/* ---------------- 字段工具 ---------------- */

/* trim 首尾空白与控制符（含 \r），并剥离成对包裹的引号 */
static void imp_ftrim(imp_f *x) {
    while (x->n > 0 && (x->buf[0] == ' ' || x->buf[0] == '\t' ||
                        x->buf[0] == '\r' || x->buf[0] == '\n')) {
        memmove(x->buf, x->buf + 1, (size_t)(x->n - 1)); x->n--;
    }
    while (x->n > 0 && (x->buf[x->n - 1] == ' ' || x->buf[x->n - 1] == '\t' ||
                        x->buf[x->n - 1] == '\r' || x->buf[x->n - 1] == '\n'))
        x->n--;
    /* 剥离包裹引号：仅当首尾各一个 " 时 */
    if (x->n >= 2 && x->buf[0] == '"' && x->buf[x->n - 1] == '"') {
        x->n -= 2;
        memmove(x->buf, x->buf + 1, (size_t)x->n);
    }
}

/* ---------------- CSV 行解析 ---------------- */

/* 从 *pp 解析一行。返回字段数（>=1）或 0 表示到末尾。
   空行自动跳过。引号字段内的逗号/换行正确吞入字段。 */
static int imp_next_row(const char **pp, imp_f *fields, int maxf) {
    const char *p = *pp;
    if (!p || !*p) return 0;
    /* 空行自动跳过（迭代，不递归：递归版遇大量连续空行会耗尽线程栈致 SIGSEGV）。
       每轮先清零字段再解析；解析完若 any=0（整行空白/逗号以外无内容）则继续下一轮。 */
    for (;;) {
        /* 上一行残留长度/首字节清零：否则字段长度累加、空字段读到上一行内容 */
        for (int i = 0; i < maxf; i++) { fields[i].n = 0; fields[i].buf[0] = 0; }
        int nf = 0, inq = 0, any = 0;
        while (*p == ' ' || *p == '\t') p++;   /* 行首空白不算内容 */
        if (!*p) { *pp = p; return 0; }
        for (;;) {
            char ch = *p;
            if (inq) {
                if (ch == '"') {
                    if (p[1] == '"') {          /* "" → 字面引号 */
                        if (fields[nf].n + 1 < IMP_FLDSZ) fields[nf].buf[fields[nf].n++] = '"';
                        p += 2; any = 1; continue;
                    }
                    inq = 0; p++; continue;      /* 关闭引号，引号本身不入字段 */
                }
                if (fields[nf].n + 1 < IMP_FLDSZ) fields[nf].buf[fields[nf].n++] = ch;
                p++; any = 1; continue;
            }
            if (ch == '"') { inq = 1; p++; continue; }
            if (ch == ',') { nf++; p++; if (nf >= maxf) nf = maxf - 1; continue; }
            if (ch == '\r') { if (p[1] == '\n') p++; break; }
            if (ch == '\n') { p++; break; }
            if (ch == 0) break;
            if (fields[nf].n + 1 < IMP_FLDSZ) fields[nf].buf[fields[nf].n++] = ch;
            p++; any = 1;
        }
        *pp = p;
        if (any) {
            for (int i = 0; i <= nf; i++) {
                imp_ftrim(&fields[i]);
                fields[i].buf[fields[i].n] = 0;   /* NUL 终止：strlen / bind_text(-1) 依赖 */
            }
            return nf + 1;
        }
        /* 整行空白（any=0）→ 继续解析下一行；到末尾 *p=0 时下一轮开头返回 0 */
    }
}

/* ---------------- 表头映射 ---------------- */

enum {
    H_SYS = 0, H_BLD, H_FLR, H_LOC, H_TYPE, H_MFR, H_MODEL,
    H_TAG, H_IP, H_STATUS, H_NOTES, H_MAX
};

/* ---------------- 层级 upsert ---------------- */

/* 按 name 查/建（buildings / systems / manufacturers / device_types） */
static long imp_by_name(const char *table, const char *name) {
    sqlite3_stmt *st = NULL;
    char sql[128];
    long id = 0;
    snprintf(sql, sizeof(sql), "SELECT id FROM %s WHERE name=?", table);
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) != SQLITE_OK) return 0;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (id > 0) return id;
    snprintf(sql, sizeof(sql), "INSERT INTO %s (name) VALUES (?)", table);
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) != SQLITE_OK) return 0;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) != SQLITE_DONE) { sqlite3_finalize(st); return 0; }
    id = sqlite3_last_insert_rowid(g_db);
    sqlite3_finalize(st);
    return id;
}

/* floors：(building_id, name) */
static long imp_floor(long bid, const char *name) {
    sqlite3_stmt *st = NULL;
    long id = 0;
    if (sqlite3_prepare_v2(g_db,
        "SELECT id FROM floors WHERE building_id=?1 AND name=?2", -1, &st, NULL)
        != SQLITE_OK)
        return 0;
    sqlite3_bind_int64(st, 1, bid);
    sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (id > 0) return id;
    if (sqlite3_prepare_v2(g_db,
        "INSERT INTO floors (name, building_id) VALUES (?1, ?2)", -1, &st, NULL)
        != SQLITE_OK)
        return 0;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, bid);
    if (sqlite3_step(st) != SQLITE_DONE) { sqlite3_finalize(st); return 0; }
    id = sqlite3_last_insert_rowid(g_db);
    sqlite3_finalize(st);
    return id;
}

/* locations：(floor_id, name) */
static long imp_location(long fid, const char *name) {
    sqlite3_stmt *st = NULL;
    long id = 0;
    if (sqlite3_prepare_v2(g_db,
        "SELECT id FROM locations WHERE floor_id=?1 AND name=?2", -1, &st, NULL)
        != SQLITE_OK)
        return 0;
    sqlite3_bind_int64(st, 1, fid);
    sqlite3_bind_text(st, 2, name, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(st) == SQLITE_ROW) id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (id > 0) return id;
    if (sqlite3_prepare_v2(g_db,
        "INSERT INTO locations (name, floor_id) VALUES (?1, ?2)", -1, &st, NULL)
        != SQLITE_OK)
        return 0;
    sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(st, 2, fid);
    if (sqlite3_step(st) != SQLITE_DONE) { sqlite3_finalize(st); return 0; }
    id = sqlite3_last_insert_rowid(g_db);
    sqlite3_finalize(st);
    return id;
}

/* 设备型号：(model_no, manufacturer_id) → models.id
   mfr<=0（厂家列留空）时 manufacturer_id 必须绑 NULL，不能绑 0：
   models.manufacturer_id 声明了 REFERENCES manufacturers(id)，且 db_open 开了
   PRAGMA foreign_keys=ON —— 绑 0 是「指向不存在厂家的外键」，INSERT 直接
   SQLITE_CONSTRAINT_FOREIGNKEY(19)，此前 imp_model 静默 return 0，导致
   CSV 导入的「型号」全部丢失（assets.model_id=0、models 表空），且无任何报错。
   查询侧同用 SQLite 的 IS（NULL 安全比较）：= 遇 NULL 永远 UNKNOWN，
   会把 manufacturer_id 为 NULL 的同型号行漏匹配、重复建型号。 */
static long imp_model(const char *model_no, long mfr) {
    sqlite3_stmt *st = NULL;
    long id = 0;
    if (sqlite3_prepare_v2(g_db,
        "SELECT id FROM models WHERE model_no=?1 AND manufacturer_id IS ?2", -1, &st, NULL)
        != SQLITE_OK)
        return 0;
    sqlite3_bind_text(st, 1, model_no, -1, SQLITE_TRANSIENT);
    if (mfr > 0) sqlite3_bind_int64(st, 2, mfr);
    else sqlite3_bind_null(st, 2);
    if (sqlite3_step(st) == SQLITE_ROW) id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (id > 0) return id;
    if (sqlite3_prepare_v2(g_db,
        "INSERT INTO models (name, model_no, manufacturer_id) VALUES (?1, ?1, ?2)",
        -1, &st, NULL) != SQLITE_OK)
        return 0;
    sqlite3_bind_text(st, 1, model_no, -1, SQLITE_TRANSIENT);
    if (mfr > 0) sqlite3_bind_int64(st, 2, mfr);
    else sqlite3_bind_null(st, 2);
    if (sqlite3_step(st) != SQLITE_DONE) { sqlite3_finalize(st); return 0; }
    id = sqlite3_last_insert_rowid(g_db);
    sqlite3_finalize(st);
    return id;
}

/* ---------------- 主入口 ---------------- */

int csv_import(const char *csv, size_t len, json_object **out,
               char *err, size_t errlen) {
    *out = NULL;
    if (err && errlen) err[0] = 0;

    if (!csv || len == 0) { if (err) snprintf(err, errlen, "空文件"); return -1; }
    if (len > IMP_MAXLEN) {
        if (err) snprintf(err, errlen, "CSV 过大（上限 256KB）");
        return -1;
    }

    /* 工作副本：跳过 UTF-8 BOM */
    const char *p = csv;
    if (len >= 3 && (unsigned char)p[0] == 0xEF &&
        (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3; len -= 3;
    }
    char *work = malloc(len + 1);
    if (!work) { if (err) snprintf(err, errlen, "内存不足"); return -1; }
    memcpy(work, p, len); work[len] = 0;
    p = work;

    imp_f *fields = calloc(IMP_MAXF, sizeof(imp_f));
    if (!fields) { free(work); if (err) snprintf(err, errlen, "内存不足"); return -1; }

    /* --- 表头 --- */
    int nh = imp_next_row((const char **)&p, fields, IMP_MAXF);
    if (nh <= 0) {
        free(fields); free(work);
        if (err) snprintf(err, errlen, "CSV 缺少表头行");
        return -1;
    }
    int col[H_MAX];
    for (int i = 0; i < H_MAX; i++) col[i] = -1;
    for (int i = 0; i < nh; i++) {
        const char *nm = fields[i].buf;
        const struct { const char *a; int k; } M[] = {
            {"系统", H_SYS}, {"系统名称", H_SYS}, {"system", H_SYS},
            {"楼栋", H_BLD}, {"楼", H_BLD}, {"building", H_BLD},
            {"楼层", H_FLR}, {"floor", H_FLR},
            {"位置", H_LOC}, {"安装位置", H_LOC}, {"location", H_LOC},
            {"设备分类", H_TYPE}, {"分类", H_TYPE}, {"device_type", H_TYPE},
            {"厂家", H_MFR}, {"品牌", H_MFR}, {"厂商", H_MFR}, {"manufacturer", H_MFR},
            {"型号", H_MODEL}, {"model_no", H_MODEL},
            {"设备名称", H_TAG}, {"设备", H_TAG}, {"名称", H_TAG},
            {"资产编号", H_TAG}, {"asset_tag", H_TAG}, {"tag", H_TAG},
            {"IP地址", H_IP}, {"IP", H_IP}, {"ip", H_IP}, {"ip_address", H_IP},
            {"状态", H_STATUS}, {"status", H_STATUS},
            {"备注", H_NOTES}, {"说明", H_NOTES}, {"notes", H_NOTES},
        };
        for (size_t k = 0; k < sizeof(M) / sizeof(M[0]); k++) {
            if (col[M[k].k] < 0 && strcmp(nm, M[k].a) == 0) { col[M[k].k] = i; break; }
        }
    }
    /* 取某语义列的值；列缺失或该行没有该列时返回空串 */
#define val(c) (((c) >= 0 && (c) < nh) ? fields[(c)].buf : "")

    /* --- 统计 --- */
    long n_rows = 0, n_created = 0, n_updated = 0, n_decl = 0, n_skip = 0;
    long n_err = 0;
    json_object *jerr = json_object_new_array();
    /* 无楼栋（未部署/备用）设备：仍按台账录入，但单独报告，让用户判断要不要留 */
    json_object *jnolb = json_object_new_array();

    /* 楼层/位置缓存：避免同一行重复查询（同表大量重复楼层名） */
    struct { char b[64]; char f[64]; long fid; } fl_cache = {0};
    struct { char b[64]; char f[64]; char l[96]; long lid; } loc_cache = {0};

    /* 带精度的拷贝：源串已做长度校验，此处只保证编译器可证明不溢出 */
#define COPY(dst, src) \
    snprintf((dst), sizeof(dst), "%.*s", (int)(size_t)sizeof(dst) - 1, (src))

    /* db_begin 失败（并发写锁冲突）必须回 503：否则后续语句逐条自动提交，
       fail: 分支的 db_rollback() 变空操作 → 部分导入永久落库。 */
    if (!db_begin()) {
        if (err && errlen) snprintf(err, errlen, "数据库忙，请稍后重试");
        free(fields); free(work);
        json_object_put(jerr); json_object_put(jnolb);
        return -2;   /* 调用方映射为 503 */
    }

    while ((nh = imp_next_row((const char **)&p, fields, IMP_MAXF)) > 0) {
        n_rows++;
        if (n_rows > IMP_MAXROWS) {
            if (err) snprintf(err, errlen, "超过 %d 行上限", IMP_MAXROWS);
            goto fail;
        }
        const char *sys = val(col[H_SYS]);
        const char *tag = val(col[H_TAG]);
        const char *bld = val(col[H_BLD]);   /* 修复：H_BLD 是语义枚举，须经 col[] 映射到实际列下标；
                                                原 val(H_BLD) 固定读第 2 列，表头乱序/缺列时把设备名当楼栋 */
        const char *flr = val(col[H_FLR]);
        const char *loc = val(col[H_LOC]);
        const char *typ = val(col[H_TYPE]);
        const char *mfr = val(col[H_MFR]);
        const char *mdl = val(col[H_MODEL]);
        const char *ip  = val(col[H_IP]);
        const char *sta = val(col[H_STATUS]);
        const char *not = val(col[H_NOTES]);

        /* 系统：必填；有系统无设备名 → 系统声明行 */
        if (!*sys) { n_skip++; continue; }

        /* 字段长度上限：超长值多为表格里的说明文字误入数据列，入库前拦下 */
        {
            const struct { const char *v; int max; const char *lb; } LIM[] = {
                {sys, 64, "系统"}, {bld, 64, "楼栋"}, {flr, 64, "楼层"},
                {loc, 96, "位置"}, {typ, 64, "设备分类"}, {mfr, 64, "厂家"},
                {mdl, 64, "型号"}, {tag, 128, "设备名称"}, {ip, 64, "IP"},
                {sta, 32, "状态"},
            };
            int bad = 0;
            for (size_t i = 0; i < sizeof(LIM) / sizeof(LIM[0]); i++) {
                int sl = (int)strlen(LIM[i].v);
                if (sl > LIM[i].max) {
                    char b[192];
                    snprintf(b, sizeof(b), "第 %ld 行：%s 字段超长（%d > %d 字符）",
                             n_rows, LIM[i].lb, sl, LIM[i].max);
                    json_object_array_add(jerr, json_object_new_string(b));
                    bad = 1; break;
                }
            }
            if (bad) { n_err++; if (n_err >= 20) goto fail; continue; }
        }

        long sys_id = imp_by_name("systems", sys);
        if (!sys_id) {
            n_err++;
            char b[256];
            snprintf(b, sizeof(b), "第 %ld 行：系统「%.*s」创建失败", n_rows, 64, sys);
            json_object_array_add(jerr, json_object_new_string(b));
            if (n_err >= 20) goto fail;
            continue;
        }
        if (!*tag) { n_decl++; continue; }

        /* 位置链路：楼栋→楼层→位置（缺楼栋时无法落位，位置列留空） */
        long loc_id = 0;
        if (!*bld) {
            if (*tag)    /* 有设备名无楼栋：表格里的"备用"设备，未部署 */
                json_object_array_add(jnolb, json_object_new_string(tag));
        } else {
            long bld_id = imp_by_name("buildings", bld);
            if (!bld_id) { n_err++; continue; }
            if (*flr) {
                long fid = 0;
                if (fl_cache.fid && !strcmp(fl_cache.b, bld) && !strcmp(fl_cache.f, flr))
                    fid = fl_cache.fid;
                else {
                    fid = imp_floor(bld_id, flr);
                    if (fid) { COPY(fl_cache.b, bld); COPY(fl_cache.f, flr);
                               fl_cache.fid = fid; }
                }
                if (fid) {
                    /* 表格常缺「位置」维度。缺省落到楼层下的「未分区」，
                       否则设备没有 location_id，系统图（按 楼栋→楼层→位置 渲染）看不到它。 */
                    const char *locname = *loc ? loc : "未分区";
                    long lid = 0;
                    if (loc_cache.lid && !strcmp(loc_cache.b, bld) &&
                        !strcmp(loc_cache.f, flr) && !strcmp(loc_cache.l, locname))
                        lid = loc_cache.lid;
                    else {
                        lid = imp_location(fid, locname);
                        if (lid) {
                            COPY(loc_cache.b, bld);
                            COPY(loc_cache.f, flr);
                            COPY(loc_cache.l, locname);
                            loc_cache.lid = lid;
                        }
                    }
                    if (lid) loc_id = lid;
                }
            }
        }

        long mfr_id = *mfr ? imp_by_name("manufacturers", mfr) : 0;
        long dt_id  = *typ ? imp_by_name("device_types", typ) : 0;
        /* 「/」是报价清单里"无品牌"的占位符，不能当型号入库 */
        long mdl_id = (*mdl && strcmp(mdl, "/") != 0) ? imp_model(mdl, mfr_id) : 0;

        /* 资产 upsert by asset_tag */
        sqlite3_stmt *st = NULL;
        long aid = 0;
        if (sqlite3_prepare_v2(g_db, "SELECT id FROM assets WHERE asset_tag=?", -1, &st, NULL)
            == SQLITE_OK) {
            sqlite3_bind_text(st, 1, tag, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_ROW) aid = sqlite3_column_int64(st, 0);
            sqlite3_finalize(st);
        }
        if (aid > 0) {
            /* 修复「伪幂等」：只更新表头中实际出现的列。旧实现无条件 UPDATE 全部字段，
               二次导入一份字段更少的 CSV 时，缺失列经 val() 返回空串，会把已录好的
               IP/状态/备注/位置/型号/厂家/分类全部清成 ''/0（线上静默丢数据）。 */
            char setbuf[512] = "updated_at=datetime('now','localtime')";
            int np = 1;
            int has[8] = {0};
            /* 顺序须与下方 bind 一致：system,location,type,mfr,model,ip,status,notes */
            has[0] = col[H_SYS]  >= 0;
            has[1] = (col[H_LOC] >= 0 || col[H_BLD] >= 0 || col[H_FLR] >= 0);
            has[2] = col[H_TYPE] >= 0;
            has[3] = col[H_MFR]  >= 0;
            has[4] = col[H_MODEL] >= 0;
            has[5] = col[H_IP]   >= 0;
            has[6] = col[H_STATUS] >= 0;
            has[7] = col[H_NOTES] >= 0;
            static const char *COLS[8] = {
                "system_id", "location_id", "device_type_id", "manufacturer_id",
                "model_id", "ip_address", "status", "notes"
            };
            for (int k = 0; k < 8; k++) {
                if (!has[k]) continue;
                char add[80];
                snprintf(add, sizeof(add), ", %s=?%d", COLS[k], np++);
                strncat(setbuf, add, sizeof(setbuf) - strlen(setbuf) - 1);
            }
            char sql[640];
            snprintf(sql, sizeof(sql), "UPDATE assets SET %s WHERE id=?%d", setbuf, np);
            if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) != SQLITE_OK) { n_err++; continue; }
            np = 1;
            if (has[0]) sqlite3_bind_int64(st, np++, sys_id);
            if (has[1]) sqlite3_bind_int64(st, np++, loc_id);
            if (has[2]) sqlite3_bind_int64(st, np++, dt_id);
            if (has[3]) sqlite3_bind_int64(st, np++, mfr_id);
            if (has[4]) sqlite3_bind_int64(st, np++, mdl_id);
            if (has[5]) sqlite3_bind_text(st, np++, ip, -1, SQLITE_TRANSIENT);
            /* 状态空值不强制写「在用」：表头无状态列时根本不 SET，有列但空则尊重空值 */
            if (has[6]) sqlite3_bind_text(st, np++, sta, -1, SQLITE_TRANSIENT);
            if (has[7]) sqlite3_bind_text(st, np++, not, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, np, aid);
            if (sqlite3_step(st) != SQLITE_DONE) { sqlite3_finalize(st); n_err++; continue; }
            sqlite3_finalize(st);
            n_updated++;
        } else {
            if (sqlite3_prepare_v2(g_db,
                "INSERT INTO assets (asset_tag, system_id, location_id, device_type_id,"
                " manufacturer_id, model_id, ip_address, status, notes)"
                " VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9)", -1, &st, NULL) != SQLITE_OK) {
                n_err++; continue;
            }
            sqlite3_bind_text(st, 1, tag, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 2, sys_id);
            sqlite3_bind_int64(st, 3, loc_id);
            sqlite3_bind_int64(st, 4, dt_id);
            sqlite3_bind_int64(st, 5, mfr_id);
            sqlite3_bind_int64(st, 6, mdl_id);
            sqlite3_bind_text(st, 7, ip, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 8, *sta ? sta : "在用", -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 9, not, -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) != SQLITE_DONE) {
                sqlite3_finalize(st);
                char b[320];
                snprintf(b, sizeof(b), "第 %ld 行：设备「%.*s」写入失败（%.*s）",
                         n_rows, 128, tag, 80, sqlite3_errmsg(g_db));
                json_object_array_add(jerr, json_object_new_string(b));
                n_err++;
                if (n_err >= 20) goto fail;
                continue;
            }
            sqlite3_finalize(st);
            n_created++;
        }
    }

    /* 回滚：导入是"全有或全无"，部分成功会留下看不出来源的半态数据 */
    if (n_err > 0) goto fail;

    db_commit();
    free(fields); free(work);

    *out = json_object_new_object();
    json_object_object_add(*out, "ok", json_object_new_boolean(1));
    json_object_object_add(*out, "rows", json_object_new_int64(n_rows));
    json_object_object_add(*out, "assets_created", json_object_new_int64(n_created));
    json_object_object_add(*out, "assets_updated", json_object_new_int64(n_updated));
    json_object_object_add(*out, "systems_declared", json_object_new_int64(n_decl));
    json_object_object_add(*out, "skipped", json_object_new_int64(n_skip));
    json_object_object_add(*out, "no_location", jnolb);   /* 无楼栋设备（备用/未部署） */
    json_object_object_add(*out, "errors", jerr);
    return 0;

fail:
    db_rollback();
    free(fields); free(work);
    /* 失败原因必须回给用户，否则"导入失败"无从排查。
       err 已被早退路径占用时不覆盖。 */
    if (err && errlen && !err[0]) {
        json_object *e = json_object_array_get_idx(jerr, 0);
        if (e && json_object_get_type(e) == json_type_string)
            snprintf(err, errlen, "%s（共 %ld 处）", json_object_get_string(e), n_err);
        else
            snprintf(err, errlen, "导入失败：数据校验不通过（%ld 处）", n_err);
    }
    json_object_put(jerr);
    json_object_put(jnolb);
    return -1;
}