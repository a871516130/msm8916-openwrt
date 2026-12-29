#include "app.h"
#include <ctype.h>
#include <unistd.h>

sqlite3 *g_db = NULL;
static char g_db_path[512] = "";

const char *db_path(void) { return g_db_path; }

/* Consistent snapshot of the live db into dest (sqlite3_backup API: safe while
   running, works on every sqlite >= 3.6.11, handles WAL correctly). */
int db_backup(const char *dest) {
    if (!g_db) return -1;
    unlink(dest);
    sqlite3 *dst = NULL;
    if (sqlite3_open(dest, &dst) != SQLITE_OK) { if (dst) sqlite3_close(dst); return -1; }
    sqlite3_backup *b = sqlite3_backup_init(dst, "main", g_db, "main");
    if (!b) { sqlite3_close(dst); unlink(dest); return -1; }
    sqlite3_backup_step(b, -1);
    int rc = sqlite3_backup_finish(b);
    sqlite3_close(dst);
    if (rc != SQLITE_OK) { unlink(dest); return -1; }
    return 0;
}

/* ---------------- schema ---------------- */

static const char *SCHEMA[] = {
    "CREATE TABLE IF NOT EXISTS device_types ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL UNIQUE,"
    "  system_id INTEGER REFERENCES systems(id) ON DELETE SET NULL,"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE TABLE IF NOT EXISTS manufacturers ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL UNIQUE,"
    "  contact TEXT DEFAULT '',"
    "  phone TEXT DEFAULT '',"
    "  email TEXT DEFAULT '',"
    "  address TEXT DEFAULT '',"
    "  notes TEXT DEFAULT ''"
    ");",

    /* 五级位置层级顶层：项目 → 区域（V3 曾精简掉，现恢复以支持层级树） */
    "CREATE TABLE IF NOT EXISTS projects ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL UNIQUE,"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE TABLE IF NOT EXISTS areas ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL,"
    "  project_id INTEGER REFERENCES projects(id) ON DELETE SET NULL,"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE TABLE IF NOT EXISTS buildings ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL,"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE TABLE IF NOT EXISTS floors ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL,"
    "  building_id INTEGER REFERENCES buildings(id) ON DELETE SET NULL,"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE TABLE IF NOT EXISTS locations ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL,"
    "  floor_id INTEGER REFERENCES floors(id) ON DELETE SET NULL,"
    "  room TEXT DEFAULT '',"
    "  description TEXT DEFAULT ''"
    ");",

    /* V3 机柜视图：轻量机柜表（位置子视图渲染 U 位图用）。
       不再要 cabinet_specs（规格模板）——rack_units 直接手填；
       不再要 ports——机柜内设备用 assets.cabinet_id + rack_unit 关联。 */
    "CREATE TABLE IF NOT EXISTS cabinets ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL,"
    "  location_id INTEGER REFERENCES locations(id) ON DELETE SET NULL,"
    "  system_id INTEGER,"
    "  rack_units INTEGER DEFAULT 0,"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE TABLE IF NOT EXISTS models ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL,"
    "  model_no TEXT DEFAULT '',"
    "  manufacturer_id INTEGER REFERENCES manufacturers(id) ON DELETE SET NULL,"
    "  device_type_id INTEGER REFERENCES device_types(id) ON DELETE SET NULL,"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE TABLE IF NOT EXISTS assets ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_tag TEXT UNIQUE,"
    "  serial_number TEXT DEFAULT '',"
    "  device_type_id INTEGER,"
    "  manufacturer_id INTEGER,"
    "  model_id INTEGER,"
    "  location_id INTEGER,"
    "  cabinet_id INTEGER,"
    "  rack_unit TEXT DEFAULT '',"
    "  port_number TEXT DEFAULT '',"
    "  status TEXT DEFAULT '在库',"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",

    /* V2: 配电箱容器内的回路（panels 装 circuits） */

    /* V2: 结构化组件（按模型 components 声明，独立表独立 CRUD） */
    /* 硬盘：存储设备的硬盘位 */
    /* 防区端子：防区模块的防区 */

    "CREATE TABLE IF NOT EXISTS door_terminals ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  term_no INTEGER NOT NULL,"
    "  door_name TEXT DEFAULT '',"
    "  door_type TEXT DEFAULT '',"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  UNIQUE(asset_id, term_no)"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_door_asset ON door_terminals(asset_id);",

    /* 结构化组件子表（models.components 声明，各自独立表，asset 删除级联清）：
       disks(硬盘) / zone_terminals(防区端子) / ccd_modules(BA箱CCD模块) /
       sensors(传感器) / circuits(配电箱回路, panel_asset_id 关联)。
       这 5 张曾被迁移误 DROP（历史 V2 清理遗留），现按组件系统需求恢复：
       UI(COMPONENT_DEFS) + assets_ensure_doors/comp_gen + assets_delete 均引用。 */
    "CREATE TABLE IF NOT EXISTS disks ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  slot_no INTEGER DEFAULT 0,"
    "  model TEXT DEFAULT '',"
    "  capacity_tb REAL,"
    "  status TEXT DEFAULT '正常',"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_disks_asset ON disks(asset_id);",
    "CREATE TABLE IF NOT EXISTS zone_terminals ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  zone_no INTEGER DEFAULT 0,"
    "  name TEXT DEFAULT '',"
    "  zone_type TEXT DEFAULT '',"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_zone_terminal_asset ON zone_terminals(asset_id);",
    "CREATE TABLE IF NOT EXISTS ccd_modules ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  slot_no INTEGER DEFAULT 0,"
    "  name TEXT DEFAULT '',"
    "  module_type TEXT DEFAULT '',"
    "  status TEXT DEFAULT '正常',"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_ccd_module_asset ON ccd_modules(asset_id);",
    "CREATE TABLE IF NOT EXISTS sensors ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  sensor_no INTEGER DEFAULT 0,"
    "  name TEXT DEFAULT '',"
    "  sensor_type TEXT DEFAULT '',"
    "  status TEXT DEFAULT '正常',"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_sensor_asset ON sensors(asset_id);",
    /* 自定义组件：模型 components 声明「自定义组件」时，设备详情按此表存实例（名称+参数+数量）。
       与门端子/硬盘等同模式（独立子表、asset 删除级联清）。 */
    "CREATE TABLE IF NOT EXISTS custom_components ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  name TEXT DEFAULT '',"
    "  params TEXT DEFAULT '',"
    "  count INTEGER DEFAULT 1,"
    "  peer_asset_id INTEGER DEFAULT 0,"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_custom_comp_asset ON custom_components(asset_id);",
    "CREATE TABLE IF NOT EXISTS circuits ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  panel_asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  circuit_no TEXT DEFAULT '',"
    "  name TEXT DEFAULT '',"
    "  breaker TEXT DEFAULT '',"
    "  cable TEXT DEFAULT '',"
    "  load_kw REAL,"
    "  peer_asset_id INTEGER,"
    "  peer_circuit_id INTEGER,"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_circuit_panel ON circuits(panel_asset_id);",
    "CREATE INDEX IF NOT EXISTS idx_circuit_peer ON circuits(peer_circuit_id);",

    /* 光模块台账：光纤口「上线」（状态=在用）时自动插入，链路两端各一条；
       端口下线/链路断开自动回收（status=在库，记录保留可追溯）。
       自动生成、不做库存管理（inventory 表 V2 已裁），只作台账与统计。
       port_id 端口被删时置 NULL（外键 ON DELETE SET NULL），台账行不丢。 */
    "CREATE TABLE IF NOT EXISTS sfp_modules ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  port_id INTEGER REFERENCES ports(id) ON DELETE SET NULL,"
    "  asset_id INTEGER,"
    "  port_number TEXT DEFAULT '',"
    "  spec TEXT DEFAULT '',"
    "  status TEXT DEFAULT '在用',"
    "  notes TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_sfp_port ON sfp_modules(port_id);",
    "CREATE INDEX IF NOT EXISTS idx_sfp_asset ON sfp_modules(asset_id);",

    /* 端口：设备端口 + 双向对端关联（peer_port_id 互相指向）。
       资产删除级联删端口（FK ON DELETE CASCADE，foreign_keys=ON）。 */
    "CREATE TABLE IF NOT EXISTS ports ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  asset_id INTEGER NOT NULL REFERENCES assets(id) ON DELETE CASCADE,"
    "  port_number TEXT DEFAULT '',"
    "  port_label TEXT DEFAULT '',"
    "  status TEXT DEFAULT '空闲',"
    "  vlan TEXT DEFAULT '',"
    "  link_type TEXT DEFAULT '',"
    "  is_uplink INTEGER DEFAULT 0,"
    "  connected_to TEXT DEFAULT '',"
    "  peer_asset_id INTEGER,"
    "  peer_port_id INTEGER,"
    "  module_inventory_id INTEGER,"
    "  description TEXT DEFAULT '',"
    "  created_at TEXT DEFAULT (datetime('now','localtime')),"
    "  updated_at TEXT DEFAULT (datetime('now','localtime'))"
    ");",
    "CREATE INDEX IF NOT EXISTS idx_ports_asset ON ports(asset_id);",
    "CREATE INDEX IF NOT EXISTS idx_ports_peer ON ports(peer_port_id);",

    /* BA 箱体内部件：CCD 模块（DDC 控制箱的 I/O 模块）与传感器 */

    "CREATE TABLE IF NOT EXISTS systems ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  name TEXT NOT NULL UNIQUE,"
    "  code TEXT DEFAULT '',"
    "  description TEXT DEFAULT ''"
    ");",

    "CREATE INDEX IF NOT EXISTS idx_assets_tag ON assets(asset_tag);",
    "CREATE INDEX IF NOT EXISTS idx_assets_serial ON assets(serial_number);",
    "CREATE INDEX IF NOT EXISTS idx_assets_status ON assets(status);",
    /* foreign-key / filter indexes (JOIN & drill-down hot paths) */
    "CREATE INDEX IF NOT EXISTS idx_assets_location ON assets(location_id);",
    "CREATE INDEX IF NOT EXISTS idx_assets_cabinet ON assets(cabinet_id);",
    "CREATE INDEX IF NOT EXISTS idx_assets_model ON assets(model_id);",
    "CREATE INDEX IF NOT EXISTS idx_assets_mfr ON assets(manufacturer_id);",
    "CREATE INDEX IF NOT EXISTS idx_assets_dtype ON assets(device_type_id);",
    "CREATE INDEX IF NOT EXISTS idx_assets_system ON assets(system_id);",
    "CREATE INDEX IF NOT EXISTS idx_assets_inv ON assets(inventory_id);",
    "CREATE INDEX IF NOT EXISTS idx_loc_floor ON locations(floor_id);",
    "CREATE INDEX IF NOT EXISTS idx_models_mfr ON models(manufacturer_id);",
    "CREATE INDEX IF NOT EXISTS idx_models_dtype ON models(device_type_id);",
    "CREATE INDEX IF NOT EXISTS idx_dtypes_system ON device_types(system_id);",
};

int db_open(const char *path) {
    /* 幂等：若已有连接（如 restore 失败回滚后重开），先关旧连接避免句柄泄漏 */
    if (g_db) { sqlite3_close(g_db); g_db = NULL; }
    int rc = sqlite3_open(path, &g_db);
    if (rc != SQLITE_OK) return -1;
    snprintf(g_db_path, sizeof(g_db_path), "%s", path);
    sqlite3_busy_timeout(g_db, 3000);
    /* cascade deletes (asset -> ports) */
    sqlite3_exec(g_db, "PRAGMA foreign_keys=ON", NULL, NULL, NULL);
    /* WAL: readers never block the writer, faster crash recovery on flash.
       NORMAL sync is safe with WAL (only loses the last transaction on power
       cut, never corrupts the db) and much kinder to embedded storage. */
    sqlite3_exec(g_db, "PRAGMA journal_mode=WAL", NULL, NULL, NULL);
    sqlite3_exec(g_db, "PRAGMA synchronous=NORMAL", NULL, NULL, NULL);
    return 0;
}

/* transaction helpers for multi-step stock/asset operations (api.c) */
/* 事务：BEGIN IMMEDIATE 立刻拿写锁，让「多语句一体事务」真的原子。
   返回 0 表示拿锁失败（并发写冲突）——调用方必须回 503，否则后续语句会逐条
   自动提交、db_commit/db_rollback 变空操作，失败路径就回滚不了。 */
int db_begin(void) { return sqlite3_exec(g_db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK; }
void db_commit(void) { sqlite3_exec(g_db, "COMMIT", NULL, NULL, NULL); }
void db_rollback(void){ sqlite3_exec(g_db, "ROLLBACK", NULL, NULL, NULL); }

/* 1 if table already has the column (used to touch updated_at only where it exists) */
int db_has_column(const char *table, const char *col) {
    char sql[128];
    snprintf(sql, sizeof(sql), "PRAGMA table_info(%s)", table);
    sqlite3_stmt *st = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *name = sqlite3_column_text(st, 1);
            if (name && strcmp((const char *)name, col) == 0) { found = 1; break; }
        }
        sqlite3_finalize(st);
    }
    return found;
}

void db_close(void) {
    if (g_db) { sqlite3_close(g_db); g_db = NULL; }
}

/* Add a column to a table if it does not already exist (idempotent). */
/* Returns 1 if the column was added now, 0 if it already existed. */
static int ensure_column(const char *table, const char *col, const char *decl) {
    char sql[256];
    snprintf(sql, sizeof(sql), "PRAGMA table_info(%s)", table);
    sqlite3_stmt *st = NULL;
    int found = 0;
    if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *name = sqlite3_column_text(st, 1);
            if (name && strcmp((const char *)name, col) == 0) { found = 1; break; }
        }
        sqlite3_finalize(st);
    }
    if (!found) {
        snprintf(sql, sizeof(sql), "ALTER TABLE %s ADD COLUMN %s %s", table, col, decl);
        sqlite3_exec(g_db, sql, NULL, NULL, NULL);
        return 1;
    }
    return 0;
}

/* 清除资产/机柜上已废弃的供电引用列：先置空（原值指向已删除的回路/PDU 表），
   再尝试 DROP COLUMN（SQLite>=3.35 才支持）；任一列失败则整批回滚，
   老版本 SQLite 下保留已置空的列，功能不受影响。 */


/* G9：领用人（assets.assigned_to）整体删除。列先清空再 DROP（SQLite>=3.35 才支持；
   老版本下保留空列，代码已不再引用，效果等同）。配置行一并删除。 */


/* 首次运行播种 6 个内置结构模板（交换机/门禁/摄像头/服务器/配电箱/机柜），
   参数定义以 JSON 存在 fields 列，用户可在设置页自行增删改。
   INSERT OR IGNORE：已存在的模板（用户改过）不会被覆盖。 */
static const char *SEED_TEMPLATES[] = {
    "INSERT OR IGNORE INTO struct_templates (name, fields) VALUES ('交换机', "
    "'[{\"k\":\"port_total\",\"l\":\"端口总数\",\"t\":\"num\",\"u\":\"口\"},{\"k\":\"sfp_ports\",\"l\":\"光口数(SFP)\",\"t\":\"num\",\"u\":\"口\"},{\"k\":\"port_speed\",\"l\":\"端口速率\",\"t\":\"text\"},{\"k\":\"power_type\",\"l\":\"供电方式\",\"t\":\"select\",\"o\":[\"交流220V\",\"直流48V\",\"POE\",\"内置电源\",\"其他\"]},{\"k\":\"rated_w\",\"l\":\"额定功率\",\"t\":\"num\",\"u\":\"W\"},{\"k\":\"dual_power\",\"l\":\"双电源\",\"t\":\"yesno\"},{\"k\":\"poe\",\"l\":\"支持POE\",\"t\":\"yesno\"}]')",
    "INSERT OR IGNORE INTO struct_templates (name, fields) VALUES ('门禁控制器', "
    "'[{\"k\":\"door_count\",\"l\":\"门数\",\"t\":\"num\",\"u\":\"门\",\"req\":1},{\"k\":\"comm\",\"l\":\"通讯方式\",\"t\":\"select\",\"o\":[\"网络\",\"RS485\",\"RS232\",\"韦根\",\"CAN\"]},{\"k\":\"reader\",\"l\":\"读卡类型\",\"t\":\"text\"},{\"k\":\"power\",\"l\":\"供电\",\"t\":\"text\"},{\"k\":\"dual_power\",\"l\":\"双电源\",\"t\":\"yesno\"}]')",
    "INSERT OR IGNORE INTO struct_templates (name, fields) VALUES ('摄像头', "
    "'[{\"k\":\"cam_type\",\"l\":\"类型\",\"t\":\"select\",\"o\":[\"枪机\",\"球机\",\"半球\",\"云台\",\"鱼眼\"]},{\"k\":\"resolution\",\"l\":\"分辨率\",\"t\":\"text\"},{\"k\":\"power\",\"l\":\"供电\",\"t\":\"select\",\"o\":[\"POE\",\"12V\",\"48V\",\"其他\"]},{\"k\":\"install_h\",\"l\":\"安装高度\",\"t\":\"num\",\"u\":\"m\"},{\"k\":\"direction\",\"l\":\"朝向/覆盖范围\",\"t\":\"text\"},{\"k\":\"online\",\"l\":\"已上线\",\"t\":\"yesno\"}]')",
    "INSERT OR IGNORE INTO struct_templates (name, fields) VALUES ('服务器', "
    "'[{\"k\":\"purpose\",\"l\":\"用途\",\"t\":\"text\"},{\"k\":\"size_u\",\"l\":\"尺寸\",\"t\":\"num\",\"u\":\"U\"},{\"k\":\"dual_power\",\"l\":\"双电源\",\"t\":\"yesno\"},{\"k\":\"bmc_ip\",\"l\":\"带外管理IP\",\"t\":\"text\"},{\"k\":\"cpu\",\"l\":\"CPU\",\"t\":\"text\"},{\"k\":\"mem\",\"l\":\"内存\",\"t\":\"text\"},{\"k\":\"disk\",\"l\":\"硬盘\",\"t\":\"text\"}]')",
    "INSERT OR IGNORE INTO struct_templates (name, fields) VALUES ('配电箱', "
    "'[{\"k\":\"loops\",\"l\":\"回路数\",\"t\":\"num\",\"u\":\"路\"},{\"k\":\"rated_a\",\"l\":\"额定电流\",\"t\":\"num\",\"u\":\"A\"},{\"k\":\"capacity_kw\",\"l\":\"容量\",\"t\":\"num\",\"u\":\"kW\"},{\"k\":\"upstream\",\"l\":\"上级回路\",\"t\":\"text\"},{\"k\":\"dual_power\",\"l\":\"双电源\",\"t\":\"yesno\"},{\"k\":\"brand\",\"l\":\"品牌\",\"t\":\"text\"}]')",
    "INSERT OR IGNORE INTO struct_templates (name, fields) VALUES ('门锁', "
    "'[{\"req\":1,\"k\":\"door_type\",\"l\":\"门型\",\"t\":\"select\",\"o\":[\"单门\",\"双门\"]},{\"req\":1,\"k\":\"lock_type\",\"l\":\"锁型\",\"t\":\"select\",\"o\":[\"磁力锁\",\"电插锁\"]},{\"k\":\"brand\",\"l\":\"品牌\",\"t\":\"text\"},{\"k\":\"power\",\"l\":\"供电\",\"t\":\"select\",\"o\":[\"12V\",\"24V\",\"其他\"]}]')",
    "INSERT OR IGNORE INTO struct_templates (name, fields) VALUES ('机柜', "
    "'[{\"k\":\"cab_type\",\"l\":\"类型\",\"t\":\"select\",\"o\":[\"落地机柜\",\"壁挂机柜\",\"网络机柜\",\"服务器机柜\",\"其他\"]},{\"k\":\"height_u\",\"l\":\"高度\",\"t\":\"num\",\"u\":\"U\"},{\"k\":\"width_mm\",\"l\":\"宽度\",\"t\":\"num\",\"u\":\"mm\"},{\"k\":\"depth_mm\",\"l\":\"深度\",\"t\":\"num\",\"u\":\"mm\"},{\"k\":\"load_kg\",\"l\":\"承重\",\"t\":\"num\",\"u\":\"kg\"},{\"k\":\"dual_power\",\"l\":\"双电源\",\"t\":\"yesno\"},{\"k\":\"color\",\"l\":\"颜色\",\"t\":\"text\"}]')",
};

/* 分类 <-> 结构模板 关联回填（块1）。
   按【名称】配对而非 id：id 随建库顺序浮动，名称才是稳定口径。
   只填空值（IS NULL 或 0）→ 用户在设置里手改过的关联不被覆盖。 */




void db_seed_templates(void) {
    for (size_t i = 0; i < sizeof(SEED_TEMPLATES) / sizeof(SEED_TEMPLATES[0]); i++)
        sqlite3_exec(g_db, SEED_TEMPLATES[i], NULL, NULL, NULL);
}

/* 台账列表默认列（与原固定表头一致：IP地址/位置/序列号/厂家/名称/型号/状态/端口） */


/* 存量库把 IP 字段从第 3 位移到「型号」之后（§18 新增 8 步流程）。
   逐行守卫 `AND sort_order=<旧种子值>`：用户手改过的排序值 ≠ 旧种子值 → 不动。
   幂等：第二次运行时条件已不成立，UPDATE 影响 0 行。 */
;



/* 表单字段默认配置：按现有表单顺序播种（改名/隐藏/排序/分组 由前端读取渲染） */


int db_migrate(void) {
    char *err = NULL;

    /* V3 精简：删掉库存 / 机柜表 / 端口 / 5 类组件表 / 结构模板等表。
       注意：projects / areas 已于 V4 恢复（位置层级树的顶层），不可再放进删除清单。 */
    {
        static const char *DT[] = {
            "cabinet_specs", "relations", "inventory", "struct_templates", "form_fields",
            "ledger_columns", "service_areas",
        };
        for (size_t i = 0; i < sizeof(DT) / sizeof(DT[0]); i++) {
            char sql[64];
            snprintf(sql, sizeof(sql), "DROP TABLE IF EXISTS %s", DT[i]);
            sqlite3_exec(g_db, sql, NULL, NULL, NULL);
        }
    }

    /* 先建表；CREATE INDEX 延后执行（列可能由下方 ensure_column 补加，
       全新库上先建索引会因列不存在而失败——S1 修复）。 */
    const char *idx[64];
    int nidx = 0;
    for (size_t i = 0; i < sizeof(SCHEMA) / sizeof(SCHEMA[0]); i++) {
        if (strncmp(SCHEMA[i], "CREATE INDEX", 12) == 0) {
            if (nidx < (int)(sizeof(idx) / sizeof(idx[0]))) idx[nidx++] = SCHEMA[i];
            continue;
        }
        if (sqlite3_exec(g_db, SCHEMA[i], NULL, NULL, &err) != SQLITE_OK) {
            fprintf(stderr, "migrate: %s\n", err ? err : "unknown");
            sqlite3_free(err);
            return -1;
        }
    }
    /* 配电模块已整体取消：删掉电源回路 / PDU 两张表（数据一并清除），
       资产与机柜改由 power_upstream（电源上级，自由文本）记录。
       表内原有索引随表一并消失。 */
    sqlite3_exec(g_db, "DROP TABLE IF EXISTS pdus;", NULL, NULL, NULL);
    sqlite3_exec(g_db, "DROP TABLE IF EXISTS power_feeds;", NULL, NULL, NULL);
    /* G9：出入库流水整体删除（表 + 索引随表消失）；领用人列由 drop_assigned_to() 处理 */
    sqlite3_exec(g_db, "DROP TABLE IF EXISTS stock_movements;", NULL, NULL, NULL);
    /* struct_id 相关索引延后到 ensure_column 之后（与 CREATE INDEX 一同缓冲，
       避免全新库上列不存在而静默失败——S1 连带修复）。 */
    if (nidx < (int)(sizeof(idx) / sizeof(idx[0]))) {
        idx[nidx++] = "CREATE INDEX IF NOT EXISTS idx_assets_struct ON assets(struct_id)";
    }
    /* V3：不再播种 struct_templates / form_fields / ledger_columns（表已删）。 */
    /* columns added after the initial release (existing databases) */
    /* V4：旧库在 V3 精简时删过 buildings.area_id，这里补回；areas 表已由上方 SCHEMA 建好 */
    ensure_column("buildings", "area_id", "INTEGER REFERENCES areas(id) ON DELETE SET NULL");
    ensure_column("assets", "power_upstream", "TEXT DEFAULT ''");   /* 电源上级（自由文本，台账填入） */
    /* model / spec parameters */
    ensure_column("models", "model_no", "TEXT DEFAULT ''");   /* 型号编号（如 S5735-L24T4X） */
    ensure_column("models", "port_count", "INTEGER DEFAULT 0");
    ensure_column("models", "sfp_ports", "INTEGER DEFAULT 0");
    ensure_column("models", "port_template", "TEXT DEFAULT ''");  /* 端口布局模板 JSON（同型号复用） */
    ensure_column("models", "appearance", "TEXT DEFAULT ''");     /* 设备外观预设（块10：1U机架/桌面/壁挂箱…） */
    ensure_column("models", "port_speed", "TEXT DEFAULT ''");
    ensure_column("models", "power_type", "TEXT DEFAULT ''");
    ensure_column("models", "power_consumption", "REAL DEFAULT 0");
    ensure_column("models", "dual_power", "INTEGER DEFAULT 0");
    ensure_column("models", "dimensions", "TEXT DEFAULT ''");
    ensure_column("models", "weight", "REAL DEFAULT 0");
    /* 5-level location hierarchy (projects -> areas -> buildings -> floors -> locations) */
    ensure_column("locations", "floor_id", "INTEGER");
    /* system membership (所属系统) */
    ensure_column("assets", "system_id", "INTEGER");
    /* inventory model: source record + inherited device params */
    ensure_column("models", "poe", "INTEGER DEFAULT 0");
    ensure_column("models", "rack_height", "INTEGER DEFAULT 1");   /* 机柜内设备 U 高度（机柜画布渲染用） */
    /* V2 模型容器化：kind= device|cabinet|panel、图标、参数模板、机柜 U 数 */
    ensure_column("models", "kind", "TEXT DEFAULT 'device'");
    ensure_column("models", "icon", "TEXT DEFAULT ''");
    ensure_column("models", "param_schema", "TEXT DEFAULT ''");
    ensure_column("models", "rack_units", "INTEGER DEFAULT 0");
    ensure_column("models", "components", "TEXT DEFAULT ''");   /* 组件声明 JSON：[{type,count/count_from,label}] */
    ensure_column("models", "friendly_name", "TEXT DEFAULT ''");  /* 友好名称（系统图/下拉优先显示） */
    ensure_column("models", "door_count", "INTEGER DEFAULT 0");   /* 门数量（门禁模型直接字段） */
    /* V2 资产所在容器（机柜/配电箱实例 id；NULL=柜外） */
    ensure_column("assets", "parent_asset_id", "INTEGER");
    /* 回路=配电箱的「端口」：前端设备（PDU/下级配电箱）+ 对端回路双向镜像（与 ports 一致） */
    ensure_column("circuits", "peer_asset_id", "INTEGER");
    ensure_column("circuits", "peer_circuit_id", "INTEGER");
    /* 回路对端方向：'up'=对端是本回路的上级（供电来源），'down'=对端是本回路的下级（被供电）。
       默认 'up'（旧数据 peer 都指上级配电箱）。与端口的 is_uplink 同语义，供拓扑定向。 */
    ensure_column("circuits", "peer_dir", "TEXT DEFAULT 'up'");
    ensure_column("device_types", "rack_mount", "INTEGER DEFAULT 1");   /* 该分类设备是否可装进机柜（UPS/配电箱等落地设备=0） */
    ensure_column("assets", "inventory_id", "INTEGER");
    ensure_column("assets", "dual_power", "INTEGER DEFAULT 0");
    ensure_column("assets", "poe", "INTEGER DEFAULT 0");
    /* one-time migration: when port_consumed is first added, assets that were issued from
       stock under the old behaviour (consumed on creation) are marked as consumed so that
       port-linking won't double-decrement. Runs only when the column is created. */
    if (ensure_column("assets", "port_consumed", "INTEGER DEFAULT 0"))
        sqlite3_exec(g_db, "UPDATE assets SET port_consumed=1 WHERE inventory_id>0", NULL, NULL, NULL);
    ensure_column("assets", "ip_address", "TEXT DEFAULT ''");        /* 摄像头上线时记录 IP */
    ensure_column("assets", "via_bridge", "INTEGER DEFAULT 0");      /* 摄像头经无线网桥接入（勾选=使用网桥）：系统图网桥角标、拓扑图摄像头与交换机之间渲染网桥 */
    ensure_column("assets", "is_bridge", "INTEGER DEFAULT 0");       /* 资产本身是无线网桥（无需上下联端口管理）：统计单独计为「网桥」 */
    /* device category under system + inventory system/category */
    ensure_column("device_types", "system_id", "INTEGER");
    ensure_column("device_types", "manufacturer_id", "INTEGER");   /* 设备分类关联厂家 */
    ensure_column("device_types", "form_fields", "TEXT NOT NULL DEFAULT ''");   /* 该分类显示哪些表单字段(JSON数组) */
    /* 结构模板：交换机/门禁/摄像头/服务器/配电箱/机柜 各自一套自定义参数 */
    ensure_column("assets", "struct_id", "INTEGER");
    ensure_column("assets", "params", "TEXT DEFAULT ''");
    ensure_column("door_terminals", "door_type", "TEXT DEFAULT ''");   /* 门型: 单门/双门 */
    ensure_column("door_terminals", "lock_type", "TEXT DEFAULT ''");    /* 门锁类型: 电磁锁/电插锁/阳极锁等 */
    ensure_column("door_terminals", "reader_mode", "TEXT DEFAULT ''");  /* 读卡器配置: 双读卡器/读卡器+开门按钮 */
    ensure_column("custom_components", "peer_asset_id", "INTEGER DEFAULT 0");      /* 组件关联的对端设备（像端口/回路那样可引用另一台设备） */
    ensure_column("device_types", "struct_template_id", "INTEGER");   /* 分类 -> 结构模板（分类自动带模板） */
    /* 交换机/收发器/板卡的上下行端口配置：此前仅前端字段不落库，编辑模型时回读为空
       导致端口模板被无条件重算覆盖（12-08 上线审查 B3）。落库后前后端口径一致。 */
    ensure_column("models", "down_count", "INTEGER DEFAULT 0");
    ensure_column("models", "down_media", "TEXT DEFAULT '网线'");
    ensure_column("models", "up_count", "INTEGER DEFAULT 0");
    ensure_column("models", "up_media", "TEXT DEFAULT '光纤'");
    /* 必须在 ensure_column 之后：绑定/锁定用的列此时才存在（顺序颠倒会静默失败） */
    /* 端口唯一约束：防端口生成重复调用产生重号（asset_id+port_number）。
       历史库可能有重号，先去重（保留最小 id）再建唯一索引，否则建索引失败会让迁移半途而废。 */
    sqlite3_exec(g_db,
        "DELETE FROM ports WHERE id NOT IN (SELECT MIN(id) FROM ports GROUP BY asset_id, port_number)",
        NULL, NULL, NULL);
    if (nidx < (int)(sizeof(idx) / sizeof(idx[0]))) {
        idx[nidx++] = "CREATE UNIQUE INDEX IF NOT EXISTS idx_ports_asset_no ON ports(asset_id, port_number)";
    }
    /* 全部列补完后才建索引（S1 修复：全新库先建表→补列→建索引） */
    for (int k = 0; k < nidx; k++) {
        if (sqlite3_exec(g_db, idx[k], NULL, NULL, &err) != SQLITE_OK) {
            fprintf(stderr, "migrate idx: %s\n", err ? err : "unknown");
            sqlite3_free(err);
            return -1;
        }
    }
    return 0;
}

/* 写库失败 → 中文提示（P1：此前把 SQLite 英文原文直接透给前端）。
   唯一约束/外键约束按常见场景映射，其它原样返回。 */
static void db_write_err(char *err, size_t errlen) {
    int ec = sqlite3_extended_errcode(g_db);
    if ((ec & 0xff) == SQLITE_CONSTRAINT) {
        const char *msg = sqlite3_errmsg(g_db);
        if (msg && strstr(msg, "UNIQUE constraint failed")) {
            if (strstr(msg, "assets.asset_tag")) snprintf(err, errlen, "该设备名称/资产编号已存在");
            else snprintf(err, errlen, "已存在同名/同编号记录，请检查");
            return;
        }
        if (msg && strstr(msg, "FOREIGN KEY constraint failed")) { snprintf(err, errlen, "关联数据不存在或已被删除"); return; }
        snprintf(err, errlen, "数据约束校验失败"); return;
    }
    snprintf(err, errlen, "%s", sqlite3_errmsg(g_db));
}

/* ---------------- column registries ---------------- */

static const col_def COLS_DEVICE_TYPES[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"system_id", "INTEGER", 1},
    {"manufacturer_id", "INTEGER", 1}, {"struct_template_id", "INTEGER", 1},
    {"rack_mount", "INTEGER", 1},
    {"description", "TEXT", 1}, {"form_fields", "TEXT", 1},
};
static const col_def COLS_MANUFACTURERS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"contact", "TEXT", 1},
    {"phone", "TEXT", 1}, {"email", "TEXT", 1}, {"address", "TEXT", 1},
    {"notes", "TEXT", 1},
};


static const col_def COLS_PROJECTS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"description", "TEXT", 1},
};
static const col_def COLS_AREAS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"project_id", "INTEGER", 1},
    {"description", "TEXT", 1},
};
static const col_def COLS_BUILDINGS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"area_id", "INTEGER", 1},
    {"description", "TEXT", 1},
};
static const col_def COLS_FLOORS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"building_id", "INTEGER", 1},
    {"description", "TEXT", 1},
};
static const col_def COLS_LOCATIONS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"floor_id", "INTEGER", 1},
    {"room", "TEXT", 1}, {"description", "TEXT", 1},
};
static const col_def COLS_CABINETS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1},
    {"location_id", "INTEGER", 1}, {"system_id", "INTEGER", 1},
    {"rack_units", "INTEGER", 1}, {"description", "TEXT", 1},
};
static const col_def COLS_SYSTEMS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"code", "TEXT", 1},
    {"description", "TEXT", 1},
};
static const col_def COLS_MODELS[] = {
    {"id", "INTEGER", 0}, {"name", "TEXT", 1}, {"model_no", "TEXT", 1},
    {"manufacturer_id", "INTEGER", 1},
    {"device_type_id", "INTEGER", 1}, {"port_count", "INTEGER", 1},
    {"sfp_ports", "INTEGER", 1},
    {"port_template", "TEXT", 1},
    {"down_count", "INTEGER", 1}, {"down_media", "TEXT", 1},
    {"up_count", "INTEGER", 1}, {"up_media", "TEXT", 1},
    {"components", "TEXT", 1},
    {"friendly_name", "TEXT", 1},
    {"door_count", "INTEGER", 1},
    {"appearance", "TEXT", 1},
    {"port_speed", "TEXT", 1}, {"power_type", "TEXT", 1},
    {"power_consumption", "REAL", 1}, {"dual_power", "INTEGER", 1},
    {"poe", "INTEGER", 1}, {"rack_height", "INTEGER", 1},
    {"dimensions", "TEXT", 1}, {"weight", "REAL", 1}, {"description", "TEXT", 1},
    /* V2 容器化字段 */
    {"kind", "TEXT", 1}, {"icon", "TEXT", 1},
    {"param_schema", "TEXT", 1}, {"rack_units", "INTEGER", 1},
};






static const col_def COLS_PORTS[] = {
    {"id", "INTEGER", 0}, {"asset_id", "INTEGER", 1}, {"port_number", "TEXT", 1},
    {"port_label", "TEXT", 1}, {"status", "TEXT", 1}, {"vlan", "TEXT", 1},
    {"link_type", "TEXT", 1}, {"is_uplink", "INTEGER", 1}, {"connected_to", "TEXT", 1}, {"peer_asset_id", "INTEGER", 1},
    {"peer_port_id", "INTEGER", 1}, {"module_inventory_id", "INTEGER", 1},
    {"description", "TEXT", 1},
};

static const col_def COLS_SFP_MODULES[] = {
    {"id", "INTEGER", 0}, {"port_id", "INTEGER", 1}, {"asset_id", "INTEGER", 1},
    {"port_number", "TEXT", 1}, {"spec", "TEXT", 1}, {"status", "TEXT", 1},
    {"notes", "TEXT", 1},
};


static const col_def COLS_DOOR_TERMINALS[] = {
    {"id", "INTEGER", 0}, {"asset_id", "INTEGER", 1}, {"term_no", "INTEGER", 1},
    {"door_name", "TEXT", 1}, {"door_type", "TEXT", 1},
    {"lock_type", "TEXT", 1}, {"reader_mode", "TEXT", 1}, {"notes", "TEXT", 1},
};

/* 结构化组件子表（与 COMPONENT_DEFS 前端字段一一对应） */
static const col_def COLS_DISKS[] = {
    {"id", "INTEGER", 0}, {"asset_id", "INTEGER", 1}, {"slot_no", "INTEGER", 1},
    {"model", "TEXT", 1}, {"capacity_tb", "REAL", 1}, {"status", "TEXT", 1}, {"notes", "TEXT", 1},
};
static const col_def COLS_ZONE_TERMINALS[] = {
    {"id", "INTEGER", 0}, {"asset_id", "INTEGER", 1}, {"zone_no", "INTEGER", 1},
    {"name", "TEXT", 1}, {"zone_type", "TEXT", 1}, {"notes", "TEXT", 1},
};
static const col_def COLS_CCD_MODULES[] = {
    {"id", "INTEGER", 0}, {"asset_id", "INTEGER", 1}, {"slot_no", "INTEGER", 1},
    {"name", "TEXT", 1}, {"module_type", "TEXT", 1}, {"status", "TEXT", 1}, {"notes", "TEXT", 1},
};
static const col_def COLS_SENSORS[] = {
    {"id", "INTEGER", 0}, {"asset_id", "INTEGER", 1}, {"sensor_no", "INTEGER", 1},
    {"name", "TEXT", 1}, {"sensor_type", "TEXT", 1}, {"status", "TEXT", 1}, {"notes", "TEXT", 1},
};
static const col_def COLS_CUSTOM_COMPONENTS[] = {
    {"id", "INTEGER", 0}, {"asset_id", "INTEGER", 1}, {"name", "TEXT", 1},
    {"params", "TEXT", 1}, {"count", "INTEGER", 1},
    {"peer_asset_id", "INTEGER", 1}, {"notes", "TEXT", 1},
};
static const col_def COLS_CIRCUITS[] = {
    {"id", "INTEGER", 0}, {"panel_asset_id", "INTEGER", 1}, {"circuit_no", "TEXT", 1},
    {"name", "TEXT", 1}, {"breaker", "TEXT", 1}, {"cable", "TEXT", 1},
    {"load_kw", "REAL", 1}, {"peer_asset_id", "INTEGER", 1},
    {"peer_circuit_id", "INTEGER", 1}, {"peer_dir", "TEXT", 1}, {"notes", "TEXT", 1},
};







static const entity_def ENTITIES[] = {{"projects",     "id ASC",  "项目",     COLS_PROJECTS,    (int)(sizeof(COLS_PROJECTS)/sizeof(col_def))},{"areas",        "id ASC",  "区域",     COLS_AREAS,       (int)(sizeof(COLS_AREAS)/sizeof(col_def))},{"device_types",  "id ASC",  "设备类型", COLS_DEVICE_TYPES,  (int)(sizeof(COLS_DEVICE_TYPES)/sizeof(col_def))},{"manufacturers", "name ASC", "厂家",   COLS_MANUFACTURERS,  (int)(sizeof(COLS_MANUFACTURERS)/sizeof(col_def))},{"buildings",     "id ASC",  "楼栋",     COLS_BUILDINGS,      (int)(sizeof(COLS_BUILDINGS)/sizeof(col_def))},{"floors",        "id ASC",  "楼层",     COLS_FLOORS,         (int)(sizeof(COLS_FLOORS)/sizeof(col_def))},{"locations",     "id ASC",  "安装位置", COLS_LOCATIONS,      (int)(sizeof(COLS_LOCATIONS)/sizeof(col_def))},{"cabinets",      "id ASC",  "机柜",   COLS_CABINETS,        (int)(sizeof(COLS_CABINETS)/sizeof(col_def))},{"models",        "id ASC",  "型号",    COLS_MODELS,         (int)(sizeof(COLS_MODELS)/sizeof(col_def))},{"systems",       "id ASC",  "系统",     COLS_SYSTEMS,        (int)(sizeof(COLS_SYSTEMS)/sizeof(col_def))},{"door_terminals", "term_no ASC, id ASC", "门端子", COLS_DOOR_TERMINALS, (int)(sizeof(COLS_DOOR_TERMINALS)/sizeof(col_def))},{"ports",         "id ASC",  "端口",    COLS_PORTS,          (int)(sizeof(COLS_PORTS)/sizeof(col_def))},{"disks",         "slot_no ASC, id ASC", "硬盘",   COLS_DISKS,          (int)(sizeof(COLS_DISKS)/sizeof(col_def))},{"zone_terminals","zone_no ASC, id ASC", "防区端子", COLS_ZONE_TERMINALS, (int)(sizeof(COLS_ZONE_TERMINALS)/sizeof(col_def))},{"ccd_modules",   "slot_no ASC, id ASC", "CCD模块", COLS_CCD_MODULES,    (int)(sizeof(COLS_CCD_MODULES)/sizeof(col_def))},{"sensors",       "sensor_no ASC, id ASC", "传感器", COLS_SENSORS,        (int)(sizeof(COLS_SENSORS)/sizeof(col_def))},{"custom_components", "id ASC", "自定义组件", COLS_CUSTOM_COMPONENTS, (int)(sizeof(COLS_CUSTOM_COMPONENTS)/sizeof(col_def))},{"circuits",      "circuit_no ASC, id ASC", "回路",   COLS_CIRCUITS,       (int)(sizeof(COLS_CIRCUITS)/sizeof(col_def))},{"sfp_modules",   "id DESC",  "光模块", COLS_SFP_MODULES,      (int)(sizeof(COLS_SFP_MODULES)/sizeof(col_def))},
};

const entity_def *entity_find(const char *seg) {
    for (size_t i = 0; i < sizeof(ENTITIES) / sizeof(ENTITIES[0]); i++) {
        if (strcmp(ENTITIES[i].table, seg) == 0) return &ENTITIES[i];
    }
    return NULL;
}

/* ---------------- generic helpers ---------------- */

static int col_is_int(const col_def *c) { return strcmp(c->ctype, "INTEGER") == 0; }
static int col_is_real(const col_def *c) { return strcmp(c->ctype, "REAL") == 0; }

/* Look up a column index by name. */
static int col_index(sqlite3_stmt *stmt, const char *name) {
    int n = sqlite3_column_count(stmt);
    for (int i = 0; i < n; i++) {
        const char *cn = sqlite3_column_name(stmt, i);
        if (cn && strcmp(cn, name) == 0) return i;
    }
    return -1;
}

/* Add a row's column value to a json object. */
static void row_to_json(sqlite3_stmt *stmt, const entity_def *e, json_object *obj) {
    for (int i = 0; i < e->ncols; i++) {
        const col_def *c = &e->cols[i];
        int idx = col_index(stmt, c->name);
        if (idx < 0) continue;
        if (col_is_int(c))
            json_object_object_add(obj, c->name, json_object_new_int64(sqlite3_column_int64(stmt, idx)));
        else if (col_is_real(c))
            json_object_object_add(obj, c->name, json_object_new_double(sqlite3_column_double(stmt, idx)));
        else {
            const unsigned char *t = sqlite3_column_text(stmt, idx);
            json_object_object_add(obj, c->name, json_object_new_string(t ? (const char *)t : ""));
        }
    }
}

/* Bind a json field value to a statement parameter if the field exists. */
static void bind_if_present(json_object *o, const col_def *c, sqlite3_stmt *stmt, int idx) {
    json_object *v = NULL;
    if (!json_object_object_get_ex(o, c->name, &v)) { sqlite3_bind_null(stmt, idx); return; }
    if (json_object_is_type(v, json_type_null)) { sqlite3_bind_null(stmt, idx); return; }
    if (col_is_int(c)) {
        long n = json_object_get_int64(v);
        /* 外键列（*_id）主键从 1 开始，0 是「未选」不是有效引用：绑 0 会撞
           FOREIGN KEY constraint failed（如模型 manufacturer_id=0 编辑报「关联数据不存在」）。
           API 直连/导入等绕过前端的路径统一兜底为 NULL。 */
        size_t cl = strlen(c->name);
        if (n == 0 && cl >= 3 && strcmp(c->name + cl - 3, "_id") == 0) { sqlite3_bind_null(stmt, idx); return; }
        sqlite3_bind_int64(stmt, idx, n);
    } else if (col_is_real(c)) {
        sqlite3_bind_double(stmt, idx, json_object_get_double(v));
    } else {
        const char *s = json_object_get_string(v);
        sqlite3_bind_text(stmt, idx, s ? s : "", -1, SQLITE_TRANSIENT);
    }
}

json_object *entity_list(const entity_def *e, const char *where) {
    char sql[512];
    snprintf(sql, sizeof(sql), "SELECT * FROM %s%s ORDER BY %s",
             e->table, where ? where : "", e->order);
    json_object *arr = json_object_new_array();
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) return arr;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        json_object *o = json_object_new_object();
        row_to_json(stmt, e, o);
        json_object_array_add(arr, o);
    }
    sqlite3_finalize(stmt);
    return arr;
}

json_object *entity_get(const entity_def *e, long id) {
    char sql[256];
    snprintf(sql, sizeof(sql), "SELECT * FROM %s WHERE id=?1", e->table);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) return NULL;
    sqlite3_bind_int64(stmt, 1, id);
    json_object *o = NULL;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        o = json_object_new_object();
        row_to_json(stmt, e, o);
    }
    sqlite3_finalize(stmt);
    return o;
}

int entity_insert(const entity_def *e, json_object *obj, long *newid, char *err, size_t errlen) {
    char sql[1024];
    char cols[512] = "";
    char marks[256] = "";
    int np = 0;
    for (int i = 0; i < e->ncols; i++) {
        const col_def *c = &e->cols[i];
        json_object *v = NULL;
        if (!c->writable) continue;
        if (!json_object_object_get_ex(obj, c->name, &v)) continue;
        if (np > 0) { strncat(cols, ",", sizeof(cols) - strlen(cols) - 1); strncat(marks, ",", sizeof(marks) - strlen(marks) - 1); }
        strncat(cols, c->name, sizeof(cols) - strlen(cols) - 1);
        strncat(marks, "?", sizeof(marks) - strlen(marks) - 1);
        np++;
    }
    if (np == 0) { snprintf(err, errlen, "no writable fields supplied"); return -1; }
    snprintf(sql, sizeof(sql), "INSERT INTO %s (%s) VALUES (%s)", e->table, cols, marks);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(err, errlen, "prepare: %s", sqlite3_errmsg(g_db)); return -1;
    }
    int idx = 1;
    for (int i = 0; i < e->ncols; i++) {
        const col_def *c = &e->cols[i];
        json_object *v = NULL;
        if (!c->writable) continue;
        if (!json_object_object_get_ex(obj, c->name, &v)) continue;
        bind_if_present(obj, c, stmt, idx++);
    }
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        db_write_err(err, errlen);
        sqlite3_finalize(stmt);
        return -1;
    }
    if (newid) *newid = sqlite3_last_insert_rowid(g_db);
    sqlite3_finalize(stmt);
    return 0;
}

/* 锁定模板（门锁）：参数定义固定，不允许经 API 改名/改字段/解锁。
   locked 列在 COLS_STRUCT_TEMPLATES 里是只读的，故 API 也无从改写它。 */
static int struct_template_locked(long id) {
    sqlite3_stmt *st = NULL;
    int locked = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT locked FROM struct_templates WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        if (sqlite3_step(st) == SQLITE_ROW) locked = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    return locked;
}

int entity_update(const entity_def *e, long id, json_object *obj, char *err, size_t errlen) {
    char sql[1024];
    char sets[512] = "";
    int np = 0;
    if (strcmp(e->table, "struct_templates") == 0 && struct_template_locked(id)) {
        snprintf(err, errlen, "该结构模板已锁定（门锁参数固定，不可自定义）");
        return -1;
    }
    for (int i = 0; i < e->ncols; i++) {
        const col_def *c = &e->cols[i];
        json_object *v = NULL;
        if (!c->writable) continue;
        if (!json_object_object_get_ex(obj, c->name, &v)) continue;
        if (np > 0) strncat(sets, ",", sizeof(sets) - strlen(sets) - 1);
        strncat(sets, c->name, sizeof(sets) - strlen(sets) - 1);
        strncat(sets, "=?", sizeof(sets) - strlen(sets) - 1);
        np++;
    }
    if (np == 0) { snprintf(err, errlen, "no writable fields supplied"); return -1; }
    /* touch updated_at on tables that have it (assets/ports/inventory) */
    int has_upd = db_has_column(e->table, "updated_at");
    if (has_upd) {
        if (np > 0) strncat(sets, ",", sizeof(sets) - strlen(sets) - 1);
        strncat(sets, "updated_at=datetime('now','localtime')", sizeof(sets) - strlen(sets) - 1);
    }
    snprintf(sql, sizeof(sql), "UPDATE %s SET %s WHERE id=?%d", e->table, sets, np + 1);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(err, errlen, "prepare: %s", sqlite3_errmsg(g_db)); return -1;
    }
    int idx = 1;
    for (int i = 0; i < e->ncols; i++) {
        const col_def *c = &e->cols[i];
        json_object *v = NULL;
        if (!c->writable) continue;
        if (!json_object_object_get_ex(obj, c->name, &v)) continue;
        bind_if_present(obj, c, stmt, idx++);
    }
    sqlite3_bind_int64(stmt, np + 1, id);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        db_write_err(err, errlen);
        sqlite3_finalize(stmt);
        return -1;
    }
    sqlite3_finalize(stmt);
    if (sqlite3_changes(g_db) == 0) { snprintf(err, errlen, "记录不存在"); return -2; }
    return 0;
}

int entity_delete(const entity_def *e, long id, char *err, size_t errlen) {
    if (strcmp(e->table, "struct_templates") == 0 && struct_template_locked(id)) {
        snprintf(err, errlen, "该结构模板已锁定（门锁参数固定，不可删除）");
        return -1;
    }
    char sql[256];
    snprintf(sql, sizeof(sql), "DELETE FROM %s WHERE id=?1", e->table);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        snprintf(err, errlen, "%s", sqlite3_errmsg(g_db)); return -1;
    }
    sqlite3_bind_int64(stmt, 1, id);
    if (sqlite3_step(stmt) != SQLITE_DONE) {
        db_write_err(err, errlen);
        sqlite3_finalize(stmt);
        return -1;
    }
    sqlite3_finalize(stmt);
    /* 0 行 = id 不存在：与业务错误区分（返回 -2，调用方回 404 而非 400） */
    if (sqlite3_changes(g_db) == 0) { snprintf(err, errlen, "记录不存在"); return -2; }
    return 0;
}

/* ---------------- ports ---------------- */

/* 链路拓扑：从点击端口所在设备出发，沿端口双向关联（peer_port_id）做设备级 BFS，
   返回整条关联链路的连通分量。纯只读。
   返回 {start:{...}, nodes:[设备...], links:[端口连线...], end:{type,text}}。
   方向：每个 link 带 from_uplink/to_uplink（端口的 is_uplink），前端据此判定上/下联层级。 */
typedef struct { long id, asset_id, peer_port_id, is_uplink; char port_number[32], link_type[32], status[32]; } trace_port_t;
typedef struct { long asset_id; char tag[128], ip[64], dt[64], kind[32], model_kind[32]; } trace_asset_t;
typedef struct { long fa, fp, fu, ta, tp, tu; char lt[32], fpn[32], tpn[32]; } trace_edge_t;

/* trace公共加载：全部端口 + 全部设备 + 设备级无向边（peer 关系去重）。
   ports_trace（单链路）与 topology_full（全网）共用。 */
static void trace_load(trace_port_t **ps_out, size_t *np_out,
                       trace_asset_t **as_out, size_t *na_out,
                       trace_edge_t **es_out, size_t *ne_out)
{
    trace_port_t *ps = NULL; size_t np = 0;
    trace_asset_t *as = NULL; size_t na = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db,
        "SELECT p.id,p.asset_id,p.peer_port_id,p.is_uplink,p.port_number,p.link_type,p.status"
        " FROM ports p", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            ps = realloc(ps, (np + 1) * sizeof(*ps));
            trace_port_t *t = &ps[np++];
            t->id = sqlite3_column_int64(st, 0);
            t->asset_id = sqlite3_column_int64(st, 1);
            t->peer_port_id = sqlite3_column_int64(st, 2);
            t->is_uplink = sqlite3_column_int64(st, 3);
            const unsigned char *x;
            x = sqlite3_column_text(st, 4); snprintf(t->port_number, sizeof(t->port_number), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 5); snprintf(t->link_type, sizeof(t->link_type), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 6); snprintf(t->status, sizeof(t->status), "%s", x ? (const char *)x : "");
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(g_db,
        "SELECT a.id,a.asset_tag,a.ip_address,dt.name,"
        " COALESCE(m.kind,''),COALESCE(m.friendly_name,'')"
        " FROM assets a LEFT JOIN device_types dt ON a.device_type_id=dt.id"
        " LEFT JOIN models m ON a.model_id=m.id", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            as = realloc(as, (na + 1) * sizeof(*as));
            trace_asset_t *a = &as[na++];
            a->asset_id = sqlite3_column_int64(st, 0);
            const unsigned char *x;
            x = sqlite3_column_text(st, 1); snprintf(a->tag, sizeof(a->tag), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 2); snprintf(a->ip, sizeof(a->ip), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 3); snprintf(a->dt, sizeof(a->dt), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 4); snprintf(a->kind, sizeof(a->kind), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 5); snprintf(a->model_kind, sizeof(a->model_kind), "%s", x ? (const char *)x : "");
        }
        sqlite3_finalize(st);
    }
    /* 无向边（设备级）：每条端口对端关联去重（双向镜像 → 只留 p.id < q.id 代表边） */
    trace_edge_t *es = NULL; size_t ne = 0;
    for (size_t i = 0; i < np; i++) {
        long qid = ps[i].peer_port_id;
        if (qid <= 0) continue;
        int qi = -1; for (size_t k = 0; k < np; k++) if (ps[k].id == qid) { qi = (int)k; break; }
        if (qi < 0 || ps[qi].asset_id == ps[i].asset_id) continue;
        if (ps[i].id >= ps[qi].id) continue;
        es = realloc(es, (ne + 1) * sizeof(*es));
        trace_edge_t *e = &es[ne++];
        e->fa = ps[i].asset_id; e->fp = ps[i].id; e->fu = ps[i].is_uplink;
        e->ta = ps[qi].asset_id; e->tp = ps[qi].id; e->tu = ps[qi].is_uplink;
        snprintf(e->lt, sizeof(e->lt), "%s", ps[i].link_type);
        snprintf(e->fpn, sizeof(e->fpn), "%s", ps[i].port_number);
        snprintf(e->tpn, sizeof(e->tpn), "%s", ps[qi].port_number);
    }
    *ps_out = ps; *np_out = np;
    *as_out = as; *na_out = na;
    *es_out = es; *ne_out = ne;
}

json_object *ports_trace(long port_id) {
    json_object *o = json_object_new_object();
    json_object *nodes = json_object_new_array();
    json_object *links = json_object_new_array();
    json_object_object_add(o, "nodes", nodes);
    json_object_object_add(o, "links", links);

    /* 一次性载入全部端口/设备/边（trace_load 公共段） */
    trace_port_t *ps = NULL; size_t np = 0;
    trace_asset_t *as = NULL; size_t na = 0;
    trace_edge_t *es = NULL; size_t ne = 0;
    trace_load(&ps, &np, &as, &na, &es, &ne);

    /* 点击端口 → 起始设备 */
    int start_idx = -1;
    for (size_t i = 0; i < np; i++) if (ps[i].id == port_id) { start_idx = (int)i; break; }
    if (start_idx < 0) {
        json_object *eo = json_object_new_object();
        json_object_object_add(eo, "type", json_object_new_string("none"));
        json_object_object_add(eo, "text", json_object_new_string("端口不存在"));
        json_object_object_add(o, "end", eo);
        json_object_object_add(o, "start", json_object_new_object());
        free(ps); free(as); free(es);
        return o;
    }
    long start_asset = ps[start_idx].asset_id;

    /* BFS 连通分量（设备级） */
    long *comp = NULL; size_t nc = 0;
    long *queue = malloc(sizeof(long) * (na ? na : 1)); size_t qh = 0, qt = 0;
    for (size_t i = 0; i < na; i++) if (as[i].asset_id == start_asset) {
        comp = realloc(comp, (nc + 1) * sizeof(long)); comp[nc++] = as[i].asset_id;
        queue[qt++] = as[i].asset_id; break;
    }
    while (qh < qt) {
        long cur = queue[qh++];
        for (size_t e = 0; e < ne; e++) {
            long nbr = -1;
            if (es[e].fa == cur) nbr = es[e].ta;
            else if (es[e].ta == cur) nbr = es[e].fa;
            if (nbr <= 0) continue;
            int seen = 0; for (size_t c = 0; c < nc; c++) if (comp[c] == nbr) { seen = 1; break; }
            if (!seen) { comp = realloc(comp, (nc + 1) * sizeof(long)); comp[nc++] = nbr; queue[qt++] = nbr; }
        }
    }
    free(queue);

    /* nodes：分量内设备 */
    for (size_t c = 0; c < nc; c++) {
        long aid = comp[c];
        for (size_t i = 0; i < na; i++) if (as[i].asset_id == aid) {
            json_object *n = json_object_new_object();
            json_object_object_add(n, "asset_id", json_object_new_int64(as[i].asset_id));
            json_object_object_add(n, "asset_tag", json_object_new_string(as[i].tag));
            json_object_object_add(n, "ip_address", json_object_new_string(as[i].ip));
            json_object_object_add(n, "device_type_name", json_object_new_string(as[i].dt));
            json_object_object_add(n, "kind", json_object_new_string(as[i].kind));
            json_object_object_add(n, "model_kind", json_object_new_string(as[i].model_kind));
            int pc = 0; for (size_t k = 0; k < np; k++) if (ps[k].asset_id == aid) pc++;
            json_object_object_add(n, "port_count", json_object_new_int(pc));
            json_object_array_add(nodes, n);
            break;
        }
    }
    /* links：分量内边 */
    size_t nl = 0;
    for (size_t e = 0; e < ne; e++) {
        int a = 0, b = 0;
        for (size_t c = 0; c < nc; c++) { if (comp[c] == es[e].fa) a = 1; if (comp[c] == es[e].ta) b = 1; }
        if (!a || !b) continue;
        json_object *l = json_object_new_object();
        json_object_object_add(l, "from_asset", json_object_new_int64(es[e].fa));
        json_object_object_add(l, "from_port_id", json_object_new_int64(es[e].fp));
        json_object_object_add(l, "from_port_no", json_object_new_string(es[e].fpn));
        json_object_object_add(l, "from_uplink", json_object_new_int64(es[e].fu));
        json_object_object_add(l, "to_asset", json_object_new_int64(es[e].ta));
        json_object_object_add(l, "to_port_id", json_object_new_int64(es[e].tp));
        json_object_object_add(l, "to_port_no", json_object_new_string(es[e].tpn));
        json_object_object_add(l, "to_uplink", json_object_new_int64(es[e].tu));
        json_object_object_add(l, "link_type", json_object_new_string(es[e].lt));
        json_object_array_add(links, l);
        nl++;
    }

    /* start 端口详情 */
    json_object *s = json_object_new_object();
    json_object_object_add(s, "port_id", json_object_new_int64(ps[start_idx].id));
    json_object_object_add(s, "asset_id", json_object_new_int64(ps[start_idx].asset_id));
    json_object_object_add(s, "port_number", json_object_new_string(ps[start_idx].port_number));
    json_object_object_add(s, "link_type", json_object_new_string(ps[start_idx].link_type));
    json_object_object_add(s, "is_uplink", json_object_new_int64(ps[start_idx].is_uplink));
    for (size_t i = 0; i < na; i++) if (as[i].asset_id == start_asset) {
        json_object_object_add(s, "asset_tag", json_object_new_string(as[i].tag));
        json_object_object_add(s, "ip_address", json_object_new_string(as[i].ip));
        json_object_object_add(s, "device_type_name", json_object_new_string(as[i].dt));
        break;
    }
    json_object_object_add(o, "start", s);

    json_object *end = json_object_new_object();
    json_object_object_add(end, "type", json_object_new_string(nc > 0 ? "ok" : "none"));
    char et[128]; snprintf(et, sizeof(et), "链路 %zu 台设备 / %zu 条连线", nc, nl);
    json_object_object_add(end, "text", json_object_new_string(et));
    json_object_object_add(o, "end", end);

    free(ps); free(as); free(es); free(comp);
    return o;
}

/* 全网拓扑：全部设备 + 全部端口对端链路组成的整张图（含无链路的孤立设备）。
   导航栏直接进拓扑图时显示全网（与单链路 trace 同构，前端按连通分量分组渲染）。 */
json_object *topology_full(void) {
    json_object *o = json_object_new_object();
    json_object *nodes = json_object_new_array();
    json_object *links = json_object_new_array();
    json_object_object_add(o, "nodes", nodes);
    json_object_object_add(o, "links", links);

    trace_port_t *ps = NULL; size_t np = 0;
    trace_asset_t *as = NULL; size_t na = 0;
    trace_edge_t *es = NULL; size_t ne = 0;
    trace_load(&ps, &np, &as, &na, &es, &ne);

    /* nodes：全部设备（孤立设备也给，前端单独分组显示「未接入链路」） */
    for (size_t i = 0; i < na; i++) {
        json_object *n = json_object_new_object();
        json_object_object_add(n, "asset_id", json_object_new_int64(as[i].asset_id));
        json_object_object_add(n, "asset_tag", json_object_new_string(as[i].tag));
        json_object_object_add(n, "ip_address", json_object_new_string(as[i].ip));
        json_object_object_add(n, "device_type_name", json_object_new_string(as[i].dt));
        json_object_object_add(n, "kind", json_object_new_string(as[i].kind));
        json_object_object_add(n, "model_kind", json_object_new_string(as[i].model_kind));
        int pc = 0; for (size_t k = 0; k < np; k++) if (ps[k].asset_id == as[i].asset_id) pc++;
        json_object_object_add(n, "port_count", json_object_new_int(pc));
        json_object_array_add(nodes, n);
    }
    /* links：全部设备级边（字段与单链路 trace 一致，前端复用 chainOrient/chainNodeHtml） */
    for (size_t e = 0; e < ne; e++) {
        json_object *l = json_object_new_object();
        json_object_object_add(l, "from_asset", json_object_new_int64(es[e].fa));
        json_object_object_add(l, "from_port_id", json_object_new_int64(es[e].fp));
        json_object_object_add(l, "from_port_no", json_object_new_string(es[e].fpn));
        json_object_object_add(l, "from_uplink", json_object_new_int64(es[e].fu));
        json_object_object_add(l, "to_asset", json_object_new_int64(es[e].ta));
        json_object_object_add(l, "to_port_id", json_object_new_int64(es[e].tp));
        json_object_object_add(l, "to_port_no", json_object_new_string(es[e].tpn));
        json_object_object_add(l, "to_uplink", json_object_new_int64(es[e].tu));
        json_object_object_add(l, "link_type", json_object_new_string(es[e].lt));
        json_object_array_add(links, l);
    }
    json_object_object_add(o, "start", json_object_new_object());
    json_object *end = json_object_new_object();
    json_object_object_add(end, "type", json_object_new_string("ok"));
    char et[160]; snprintf(et, sizeof(et), "全网 %zu 台设备 / %zu 条连线", na, ne);
    json_object_object_add(end, "text", json_object_new_string(et));
    json_object_object_add(o, "end", end);

    free(ps); free(as); free(es);
    return o;
}
json_object *ports_list(long asset_id) {
    json_object *arr = json_object_new_array();
    sqlite3_stmt *stmt = NULL;
    /* asset_id<=0 表示"全部端口"（全局端口管理页 G5）。
       动态拼 WHERE：= ?1 精确过滤，否则拼一个恒真条件（SQLite 的 IN(?1,1) 无法表达"全匹配"，
       绑 NULL 只会让整行求值为 unknown）。参数只在该子句出现时才绑定。 */
    char sql[1024];
    snprintf(sql, sizeof(sql),
             "SELECT p.*,"
             " pa.asset_tag AS peer_asset_tag, pa.serial_number AS peer_serial,"
             " pa.ip_address AS peer_ip,"
             " dt.name AS peer_device_type_name, pp.port_number AS peer_port_number,"
             /* 所属设备名/分类名：全局端口页（不带 asset_id）要靠它显示"哪台设备的哪口" */
             " a.asset_tag AS asset_tag, dt2.name AS device_type_name,"
             /* 已插光模块规格：光纤口上线自动插入（见 port_sfp_sync） */
             " COALESCE(m.spec,'') AS module_spec"
             " FROM ports p"
             " LEFT JOIN assets pa ON p.peer_asset_id=pa.id"
             " LEFT JOIN device_types dt ON pa.device_type_id=dt.id"
             " LEFT JOIN ports pp ON p.peer_port_id=pp.id"
             " LEFT JOIN assets a ON p.asset_id=a.id"
             " LEFT JOIN device_types dt2 ON a.device_type_id=dt2.id"
             " LEFT JOIN sfp_modules m ON m.id=p.module_inventory_id AND m.status='在用'"
             " WHERE %s"
             " ORDER BY a.asset_tag ASC, a.id ASC, p.port_number ASC, p.id ASC",
             asset_id > 0 ? "p.asset_id = ?1" : "p.asset_id = p.asset_id");
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) return arr;
    if (asset_id > 0) sqlite3_bind_int64(stmt, 1, asset_id);
    const entity_def e = {"ports", "id ASC", "端口", COLS_PORTS, (int)(sizeof(COLS_PORTS)/sizeof(col_def))};
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        json_object *o = json_object_new_object();
        row_to_json(stmt, &e, o);
        /* joined display fields */
        const char *extra[] = {"peer_asset_tag","peer_serial","peer_ip","peer_device_type_name",
                               "peer_port_number","asset_tag","device_type_name","module_spec"};
        for (size_t k = 0; k < sizeof(extra)/sizeof(extra[0]); k++) {
            int idx = col_index(stmt, extra[k]);
            if (idx < 0) continue;
            const unsigned char *t = sqlite3_column_text(stmt, idx);
            json_object_object_add(o, extra[k], json_object_new_string(t ? (const char *)t : ""));
        }
        json_object_array_add(arr, o);
    }
    sqlite3_finalize(stmt);
    return arr;
}

/* 单端口完整字段（含对端/所属设备 join）：编辑端口表单需要
   peer_ip / peer_asset_tag / peer_port_number（S12 修复）。 */
json_object *port_get_full(long port_id) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db,
        "SELECT p.*,"
        " pa.asset_tag AS peer_asset_tag, pa.serial_number AS peer_serial,"
        " pa.ip_address AS peer_ip,"
        " dt.name AS peer_device_type_name, pp.port_number AS peer_port_number,"
        " a.asset_tag AS asset_tag, dt2.name AS device_type_name,"
        " COALESCE(m.spec,'') AS module_spec"
        " FROM ports p"
        " LEFT JOIN assets pa ON p.peer_asset_id=pa.id"
        " LEFT JOIN device_types dt ON pa.device_type_id=dt.id"
        " LEFT JOIN ports pp ON p.peer_port_id=pp.id"
        " LEFT JOIN assets a ON p.asset_id=a.id"
        " LEFT JOIN device_types dt2 ON a.device_type_id=dt2.id"
        " LEFT JOIN sfp_modules m ON m.id=p.module_inventory_id AND m.status='在用'"
        " WHERE p.id=?1", -1, &stmt, NULL) != SQLITE_OK) return NULL;
    sqlite3_bind_int64(stmt, 1, port_id);
    json_object *o = NULL;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const entity_def e = {"ports", "id ASC", "端口", COLS_PORTS, (int)(sizeof(COLS_PORTS)/sizeof(col_def))};
        o = json_object_new_object();
        row_to_json(stmt, &e, o);
        const char *extra[] = {"peer_asset_tag","peer_serial","peer_ip","peer_device_type_name",
                               "peer_port_number","asset_tag","device_type_name","module_spec"};
        for (size_t k = 0; k < sizeof(extra)/sizeof(extra[0]); k++) {
            int idx = col_index(stmt, extra[k]);
            if (idx < 0) continue;
            const unsigned char *t = sqlite3_column_text(stmt, idx);
            json_object_object_add(o, extra[k], json_object_new_string(t ? (const char *)t : ""));
        }
    }
    sqlite3_finalize(stmt);
    return o;
}

/* After a port is created/updated, mirror the link onto the peer port so that
 * 本端 <-> 对端 are mutually linked (bidirectional). */
/* 对端端口号 → 对端设备上的端口 id：已存在则复用，不存在则自动创建（状态=在用，即自动上线）。
   供「本端端口填对端端口号」使用：无需提前在对端设备上手动建端口。
   link_type：自动创建时对端口沿用本端介质（光纤链路两端都是光口，否则对端口不会自动插光模块）。 */
long db_ports_ensure_peer(long peer_asset, const char *port_no, const char *link_type) {
    if (peer_asset <= 0 || !port_no || !*port_no) return 0;
    sqlite3_stmt *st = NULL;
    long pid = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT id FROM ports WHERE asset_id=?1 AND port_number=?2", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, peer_asset);
        sqlite3_bind_text(st, 2, port_no, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) pid = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    if (pid > 0) return pid;
    if (sqlite3_prepare_v2(g_db,
        "INSERT INTO ports (asset_id, port_number, status, link_type, connected_to, created_at, updated_at)"
        " VALUES (?1,?2,'在用',?3,'',datetime('now','localtime'),datetime('now','localtime'))",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, peer_asset);
        sqlite3_bind_text(st, 2, port_no, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 3, (link_type && *link_type) ? link_type : "电口", -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_DONE) pid = sqlite3_last_insert_rowid(g_db);
        sqlite3_finalize(st);
    }
    return pid;
}
/* ---------------- 光模块：光纤口上线自动插入 / 下线自动回收 ----------------
 * 一条光纤链路两端各插一个光模块（本端一个、对端一个），由 ports_after_save 触发：
 * 端口被链路建立或状态改为「在用」即自动插入，链路断开/状态回到空闲备用即回库
 * （status=在库，台账行保留可追溯）。自动生成、不做库存管理。 */

/* 模块规格：按所属设备型号的 port_speed 推断。100G 必须先于 10G 判断
   （"100G" 也含子串 "10G"）。型号未填 port_speed 时给通用值，不瞎猜具体型号。 */
static void sfp_module_spec(long asset_id, char *buf, size_t n) {
    buf[0] = '\0';
    sqlite3_stmt *st = NULL;
    char ps[64] = "";
    if (sqlite3_prepare_v2(g_db,
            "SELECT COALESCE(m.port_speed,'') FROM assets a"
            " LEFT JOIN models m ON a.model_id=m.id WHERE a.id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, asset_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            /* sqlite3_column_text 的指针只在 finalize 前有效，必须先拷进本地缓冲 */
            const unsigned char *t = sqlite3_column_text(st, 0);
            snprintf(ps, sizeof(ps), "%s", t ? (const char *)t : "");
        }
        sqlite3_finalize(st);
        const char *s = ps;
        if (!*s) snprintf(buf, n, "SFP 光模块");
        else if (strstr(s, "100G")) snprintf(buf, n, "QSFP28 100G");
        else if (strstr(s, "40G")) snprintf(buf, n, "QSFP+ 40G");
        else if (strstr(s, "25G")) snprintf(buf, n, "SFP28 25G");
        else if (strstr(s, "万兆") || strstr(s, "10G") || strstr(s, "10GE")) snprintf(buf, n, "SFP+ 万兆");
        else if (strstr(s, "千兆") || strstr(s, "1G") || strstr(s, "GE")) snprintf(buf, n, "SFP 千兆");
        else snprintf(buf, n, "%s 光模块", s);
    }
}

/* 模块当前挂在哪个端口（0 = 已回库） */
static long sfp_module_of_port(long module_id) {
    sqlite3_stmt *st = NULL;
    long v = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT COALESCE(port_id,0) FROM sfp_modules WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, module_id);
        if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return v;
}

/* 模块回库 → 下线即删除记录：项目无库存，模块只在光纤链路在线时存在，
   上线自动建、下线/拆链/设备删除自动销（不留库存历史）。 */
static void sfp_module_release(long module_id) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "DELETE FROM sfp_modules WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, module_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

static void port_clear_module(long port_id) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db,
            "UPDATE ports SET module_inventory_id=0, updated_at=datetime('now','localtime') WHERE id=?1",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

/* 设备类型关键词匹配：按 设备分类名 / 型号名 / 友好名 的任一关键词命中。
   供「光纤收发器/光端机」「配线架」等特殊设备判定复用。 */
static int asset_type_kw(long asset_id, const char *const *KW, size_t n) {
    if (asset_id <= 0 || !KW || !n) return 0;
    sqlite3_stmt *st = NULL;
    int hit = 0;
    if (sqlite3_prepare_v2(g_db,
            "SELECT COALESCE(m.name,''), COALESCE(m.friendly_name,''), COALESCE(dt.name,'')"
            " FROM assets a"
            " LEFT JOIN models m ON a.model_id=m.id"
            " LEFT JOIN device_types dt ON a.device_type_id=dt.id"
            " WHERE a.id=?1",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, asset_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            char buf[192];
            for (int c = 0; c < 3 && !hit; c++) {
                const unsigned char *t = sqlite3_column_text(st, c);
                snprintf(buf, sizeof(buf), "%s", t ? (const char *)t : "");
                for (size_t k = 0; k < n && !hit; k++)
                    if (strstr(buf, KW[k])) hit = 1;
            }
        }
        sqlite3_finalize(st);
    }
    return hit;
}

/* 光纤收发器（光电转换器 / 光端机）：设备本身完成光电转换，
   光纤口不再另插光模块（否则会把收发器误当成要装模块的 SFP 笼子）。 */
static int asset_is_media_converter(long asset_id) {
    static const char *KW[] = {
        "收发器", "光电转换", "光端机", "收发一体", "光电收发",
        "media converter", "converter", "transceiver",
    };
    return asset_type_kw(asset_id, KW, sizeof(KW)/sizeof(KW[0]));
}

/* 配线架 / 配线箱：被动跳接设备，无 SFP 笼子，光纤只做物理直通。
   光纤口不插光模块——但只排除自身端口，交换机侧照常插
   （与收发器「整条链路排除」不同：交换机→配线架→终端 时交换机光口仍需模块）。 */
static int asset_is_patch_panel(long asset_id) {
    static const char *KW[] = {
        "配线架", "配线箱", "patch panel", "patchpanel", "光纤配线",
    };
    return asset_type_kw(asset_id, KW, sizeof(KW)/sizeof(KW[0]));
}

void port_sfp_sync(long port_id) {
    if (port_id <= 0) return;
    sqlite3_stmt *st = NULL;
    long asset = 0, mid = 0;
    char pno[64] = "", lt[32] = "", sts[16] = "";
    if (sqlite3_prepare_v2(g_db,
            "SELECT asset_id, COALESCE(port_number,''), COALESCE(link_type,''), COALESCE(status,''),"
            " COALESCE(module_inventory_id,0) FROM ports WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            asset = sqlite3_column_int64(st, 0);
            const unsigned char *t;
            t = sqlite3_column_text(st, 1); snprintf(pno, sizeof(pno), "%s", t ? (const char *)t : "");
            t = sqlite3_column_text(st, 2); snprintf(lt, sizeof(lt), "%s", t ? (const char *)t : "");
            t = sqlite3_column_text(st, 3); snprintf(sts, sizeof(sts), "%s", t ? (const char *)t : "");
            mid = sqlite3_column_int64(st, 4);
        }
        sqlite3_finalize(st);
    }
    if (asset <= 0) return;
    int fiber = strstr(lt, "光纤") != NULL || strcmp(lt, "光口") == 0;
    int inuse = strcmp(sts, "在用") == 0;
    /* 光纤收发器：链路任一端用了收发器（本机或对端设备），整条链路都不插光模块。
       收发器本身完成光电转换，成对使用时两端都不再另装模块。 */
    long peer_asset = 0;
    if (sqlite3_prepare_v2(g_db,
            "SELECT COALESCE(peer_asset_id,0) FROM ports WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        if (sqlite3_step(st) == SQLITE_ROW) peer_asset = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    int converter = asset_is_media_converter(asset)
                 || (peer_asset > 0 && asset_is_media_converter(peer_asset));
    /* 配线架：只排除自身端口（交换机侧照常插），与收发器「整条链路排除」不同 */
    int patch = asset_is_patch_panel(asset);
    if (!fiber || !inuse || converter || patch) {   /* 电口 / 未上线 / 链路含收发器 / 配线架：已插的模块删除 */
        if (mid > 0) { sfp_module_release(mid); port_clear_module(port_id); }
        return;
    }
    char spec[80];
    sfp_module_spec(asset, spec, sizeof(spec));
    if (mid > 0 && sfp_module_of_port(mid) == port_id) {
        /* 已插：刷新设备/端口/规格，不重复发模块 */
        if (sqlite3_prepare_v2(g_db,
                "UPDATE sfp_modules SET port_id=?1, asset_id=?2, port_number=?3, spec=?4, status='在用',"
                " updated_at=datetime('now','localtime') WHERE id=?5", -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, port_id);
            sqlite3_bind_int64(st, 2, asset);
            sqlite3_bind_text(st, 3, pno, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 4, spec, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 5, mid);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
        return;
    }
    /* 未插：新建一条台账并挂到端口 */
    if (sqlite3_prepare_v2(g_db,
            "INSERT INTO sfp_modules (port_id, asset_id, port_number, spec, status, created_at, updated_at)"
            " VALUES (?1,?2,?3,?4,'在用',datetime('now','localtime'),datetime('now','localtime'))",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        sqlite3_bind_int64(st, 2, asset);
        sqlite3_bind_text(st, 3, pno, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(st, 4, spec, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_DONE) {
            long nid = sqlite3_last_insert_rowid(g_db);
            sqlite3_finalize(st);
            st = NULL;
            if (sqlite3_prepare_v2(g_db,
                    "UPDATE ports SET module_inventory_id=?1, updated_at=datetime('now','localtime') WHERE id=?2",
                    -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, nid);
                sqlite3_bind_int64(st, 2, port_id);
                sqlite3_step(st);
                sqlite3_finalize(st);
            }
        } else {
            sqlite3_finalize(st);
            st = NULL;
        }
    }
}

void ports_after_save(long port_id) {
    sqlite3_stmt *st = NULL;
    long this_asset = 0, peer_port = 0;
    char peer_tag[128] = "", this_lt[32] = "";
    if (sqlite3_prepare_v2(g_db,
            "SELECT asset_id, peer_port_id, COALESCE(link_type,'') FROM ports WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            this_asset = sqlite3_column_int64(st, 0);
            peer_port = sqlite3_column_int64(st, 1);
            const unsigned char *t = sqlite3_column_text(st, 2);
            snprintf(this_lt, sizeof(this_lt), "%s", t ? (const char *)t : "");
        }
        sqlite3_finalize(st);
    }
    if (peer_port <= 0 || this_asset <= 0) {
        /* 本端对端被清空：清掉所有仍指向本端口的对端镜像，避免链路残留（M5 修复）。
           这些镜像端口的链路也断了 → 状态回空闲、光模块回库（否则留一条「在用但无链路」的尾巴）。
           先取出它们的模块 id，清理后再逐个归还。 */
        long orph_m[32];
        int no = 0;
        if (sqlite3_prepare_v2(g_db,
                "SELECT id, COALESCE(module_inventory_id,0) FROM ports WHERE peer_port_id=?1 AND id<>?2",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, port_id);
            sqlite3_bind_int64(st, 2, peer_port);
            while (sqlite3_step(st) == SQLITE_ROW && no < 32) {
                orph_m[no] = sqlite3_column_int64(st, 1);
                no++;
            }
            sqlite3_finalize(st);
        }
        if (sqlite3_prepare_v2(g_db,
            "UPDATE ports SET peer_asset_id=NULL, peer_port_id=NULL, connected_to='',"
            " status=CASE WHEN status='在用' THEN '空闲' ELSE status END,"
            " module_inventory_id=0, updated_at=datetime('now','localtime') WHERE peer_port_id=?1",
            -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, port_id);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
        for (int i = 0; i < no; i++)
            if (orph_m[i] > 0) sfp_module_release(orph_m[i]);
        port_sfp_sync(port_id);   /* 链路断了 → 本端光纤口的模块回库 */
        return;
    }

    /* asset tag of the local (this) asset, used as peer display name */
    if (sqlite3_prepare_v2(g_db, "SELECT asset_tag FROM assets WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, this_asset);
        if (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *t = sqlite3_column_text(st, 0);
            snprintf(peer_tag, sizeof(peer_tag), "%s", t ? (const char *)t : "");
        }
        sqlite3_finalize(st);
    }
    /* 本端口改连到新对端：清除其它仍指向本端口的残留镜像（排除新对端本身），
       否则旧对端仍显示已连接（M5 修复） */
    if (sqlite3_prepare_v2(g_db,
        "UPDATE ports SET peer_asset_id=NULL, peer_port_id=NULL, connected_to='',"
        " updated_at=datetime('now','localtime') WHERE peer_port_id=?1 AND id<>?2",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        sqlite3_bind_int64(st, 2, peer_port);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    /* mirror onto the peer port: peer_asset_id=this asset, peer_port_id=this port
       + 对端端口自动上线：空闲/备用 → 在用（用户填了本端口对端端口即视为建立链路） */
    if (sqlite3_prepare_v2(g_db,
        "UPDATE ports SET peer_asset_id=?1, peer_port_id=?2,"
        " connected_to=CASE WHEN connected_to='' THEN ?3 ELSE connected_to END,"
        " status=CASE WHEN status IN ('空闲','备用') THEN '在用' ELSE status END,"
        " updated_at=datetime('now','localtime') WHERE id=?4 AND asset_id<>?1",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, this_asset);
        sqlite3_bind_int64(st, 2, port_id);
        sqlite3_bind_text(st, 3, peer_tag, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 4, peer_port);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    /* 链路介质两端必须一致，且以「本端」为准：一条链路只有一种介质。
       自动创建的对端端口占位介质是「电口」；对端若是光纤而本端是网线（罕见的手工不一致），
       也按本端归正——否则会出现「本端网线、对端插了光模块」这种半吊子链路。
       只有 光纤/网线 两种真实介质才强制同步（兼容旧数据值「铜缆」）；
       无线/未知/空 不改对端（各自按自身介质判定）。 */
    if (strstr(this_lt, "光纤") != NULL || strcmp(this_lt, "铜缆") == 0 || strcmp(this_lt, "网线") == 0) {
        if (sqlite3_prepare_v2(g_db,
            "UPDATE ports SET link_type=?1, updated_at=datetime('now','localtime')"
            " WHERE id=?2 AND link_type<>?1",
            -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_text(st, 1, this_lt, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 2, peer_port);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
    }
    /* 光模块自动插入：本端 + 对端各一条（幂等，已插则只刷新） */
    port_sfp_sync(port_id);
    port_sfp_sync(peer_port);
}

/* ---------------- 回路（配电箱的「端口」） ----------------
 * 配电箱复用交换机的端口模型：回路号=端口号，前端设备=对端设备，
 * 上下级=对端回路（peer_circuit_id 双向镜像）。增删改查与端口一致。 */

/* 对端回路号 → 对端配电箱上的回路 id：已存在则复用，不存在则自动创建（与 db_ports_ensure_peer 一致）。 */
long db_circuits_ensure_peer(long peer_asset, const char *circuit_no) {
    if (peer_asset <= 0 || !circuit_no || !*circuit_no) return 0;
    sqlite3_stmt *st = NULL;
    long cid = 0;
    if (sqlite3_prepare_v2(g_db,
        "SELECT id FROM circuits WHERE panel_asset_id=?1 AND circuit_no=?2", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, peer_asset);
        sqlite3_bind_text(st, 2, circuit_no, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) cid = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    if (cid > 0) return cid;
    if (sqlite3_prepare_v2(g_db,
        "INSERT INTO circuits (panel_asset_id, circuit_no, created_at, updated_at)"
        " VALUES (?1,?2,datetime('now','localtime'),datetime('now','localtime'))",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, peer_asset);
        sqlite3_bind_text(st, 2, circuit_no, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_DONE) cid = sqlite3_last_insert_rowid(g_db);
        sqlite3_finalize(st);
    }
    return cid;
}

/* 回路保存后：双向镜像链路到对端回路，并清掉指向本回路的旧镜像（与 ports_after_save 一致）。
   peer_dir 方向语义：'up'=对端是本回路的上级（供电来源）；'down'=对端是本回路的下级（被供电）。
   镜像到对端时方向取反（本回路是 A 的上级 ⇔ A 是本回路的下级）。 */
void circuits_after_save(long circuit_id) {
    sqlite3_stmt *st = NULL;
    long this_panel = 0, peer_circuit = 0;
    char this_dir[8] = "up";
    if (sqlite3_prepare_v2(g_db,
        "SELECT panel_asset_id, peer_circuit_id, peer_dir FROM circuits WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, circuit_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            this_panel = sqlite3_column_int64(st, 0);
            peer_circuit = sqlite3_column_int64(st, 1);
            const unsigned char *d = sqlite3_column_text(st, 2);
            if (d) snprintf(this_dir, sizeof(this_dir), "%s", (const char *)d);
        }
        sqlite3_finalize(st);
    }
    if (peer_circuit <= 0 || this_panel <= 0) {
        if (sqlite3_prepare_v2(g_db,
            "UPDATE circuits SET peer_asset_id=NULL, peer_circuit_id=NULL,"
            " updated_at=datetime('now','localtime') WHERE peer_circuit_id=?1",
            -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, circuit_id);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
        return;
    }
    /* 本回路改连到新对端：清除其它仍指向本回路的残留镜像（排除新对端本身） */
    if (sqlite3_prepare_v2(g_db,
        "UPDATE circuits SET peer_asset_id=NULL, peer_circuit_id=NULL,"
        " updated_at=datetime('now','localtime') WHERE peer_circuit_id=?1 AND id<>?2",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, circuit_id);
        sqlite3_bind_int64(st, 2, peer_circuit);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    /* 镜像到对端回路：peer_asset_id=本配电箱，peer_circuit_id=本回路，方向取反 */
    const char *mirror_dir = (strcmp(this_dir, "down") == 0) ? "up" : "down";
    if (sqlite3_prepare_v2(g_db,
        "UPDATE circuits SET peer_asset_id=?1, peer_circuit_id=?2, peer_dir=?3,"
        " updated_at=datetime('now','localtime') WHERE id=?4 AND panel_asset_id<>?5",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, this_panel);
        sqlite3_bind_int64(st, 2, circuit_id);
        sqlite3_bind_text(st, 3, mirror_dir, -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 4, peer_circuit);
        sqlite3_bind_int64(st, 5, this_panel);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

/* 配电拓扑（多跳追踪）：点回路 → 配电箱↔前端设备（PDU/下级配电箱）的整条配电链路。
   与 ports_trace 同构：{start, nodes, links, end}；links 带回路号。
   from/to_uplink 按 peer_dir 定向（'up'=对端是上级），前端 chainOrient 据此排上/下层级。 */
typedef struct { long id, panel_asset_id, peer_circuit_id, peer_asset_id; char circuit_no[32], breaker[32]; int is_up; } trace_circuit_t;

json_object *circuits_trace(long circuit_id) {
    json_object *o = json_object_new_object();
    json_object *nodes = json_object_new_array();
    json_object *links = json_object_new_array();
    json_object_object_add(o, "nodes", nodes);
    json_object_object_add(o, "links", links);

    trace_circuit_t *cs = NULL; size_t nc2 = 0;
    trace_asset_t *as = NULL; size_t na = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db,
        "SELECT id,panel_asset_id,peer_circuit_id,peer_asset_id,circuit_no,breaker,"
        " COALESCE(peer_dir,'up') FROM circuits",
        -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            cs = realloc(cs, (nc2 + 1) * sizeof(*cs));
            trace_circuit_t *t = &cs[nc2++];
            t->id = sqlite3_column_int64(st, 0);
            t->panel_asset_id = sqlite3_column_int64(st, 1);
            t->peer_circuit_id = sqlite3_column_int64(st, 2);
            t->peer_asset_id = sqlite3_column_int64(st, 3);
            const unsigned char *x = sqlite3_column_text(st, 4);
            snprintf(t->circuit_no, sizeof(t->circuit_no), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 5);
            snprintf(t->breaker, sizeof(t->breaker), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 6);
            t->is_up = (x && sqlite3_strnicmp((const char *)x, "up", 2) == 0) ? 1 : 0;
        }
        sqlite3_finalize(st);
    }
    if (sqlite3_prepare_v2(g_db,
        "SELECT a.id,a.asset_tag,a.ip_address,dt.name,"
        " COALESCE(m.kind,''),COALESCE(m.friendly_name,'')"
        " FROM assets a LEFT JOIN device_types dt ON a.device_type_id=dt.id"
        " LEFT JOIN models m ON a.model_id=m.id", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            as = realloc(as, (na + 1) * sizeof(*as));
            trace_asset_t *a = &as[na++];
            a->asset_id = sqlite3_column_int64(st, 0);
            const unsigned char *x;
            x = sqlite3_column_text(st, 1); snprintf(a->tag, sizeof(a->tag), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 2); snprintf(a->ip, sizeof(a->ip), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 3); snprintf(a->dt, sizeof(a->dt), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 4); snprintf(a->kind, sizeof(a->kind), "%s", x ? (const char *)x : "");
            x = sqlite3_column_text(st, 5); snprintf(a->model_kind, sizeof(a->model_kind), "%s", x ? (const char *)x : "");
        }
        sqlite3_finalize(st);
    }

    int start_idx = -1;
    for (size_t i = 0; i < nc2; i++) if (cs[i].id == circuit_id) { start_idx = (int)i; break; }
    if (start_idx < 0) {
        json_object *eo = json_object_new_object();
        json_object_object_add(eo, "type", json_object_new_string("none"));
        json_object_object_add(eo, "text", json_object_new_string("回路不存在"));
        json_object_object_add(o, "end", eo);
        json_object_object_add(o, "start", json_object_new_object());
        free(cs); free(as);
        return o;
    }
    long start_asset = cs[start_idx].panel_asset_id;

    /* 设备级无向边：回路→对端回路（双向镜像，只留 c.id < 对端.id 的代表边）；
       无对端回路但有前端设备（如 PDU 末端）时，直接连到该设备。 */
    trace_edge_t *es = NULL; size_t ne = 0;
    for (size_t i = 0; i < nc2; i++) {
        long oth_circuit = 0; char oth_no[32] = ""; long oth_asset = 0;
        int qi = -1;
        if (cs[i].peer_circuit_id > 0) {
            for (size_t k = 0; k < nc2; k++) if (cs[k].id == cs[i].peer_circuit_id) { qi = (int)k; break; }
        }
        if (qi >= 0) {
            oth_circuit = cs[qi].id; oth_asset = cs[qi].panel_asset_id;
            snprintf(oth_no, sizeof(oth_no), "%s", cs[qi].circuit_no);
            if (oth_asset == cs[i].panel_asset_id) continue;
            if (cs[i].id >= oth_circuit) continue;   /* 双向镜像去重 */
        } else if (cs[i].peer_asset_id > 0 && cs[i].peer_asset_id != cs[i].panel_asset_id) {
            oth_asset = cs[i].peer_asset_id;
        } else {
            continue;
        }
        es = realloc(es, (ne + 1) * sizeof(*es));
        trace_edge_t *e = &es[ne++];
        e->fa = cs[i].panel_asset_id; e->fp = cs[i].id;
        e->fu = cs[i].is_up;                 /* 对端是本回路的上级 → 本端向上联 */
        e->ta = oth_asset; e->tp = oth_circuit;
        e->tu = (qi >= 0) ? cs[qi].is_up : 0;  /* 对端回路自己是否也向上联；无回路设备端恒 0 */
        snprintf(e->lt, sizeof(e->lt), "%s", cs[i].breaker);   /* 空开型号当链路类型显示 */
        snprintf(e->fpn, sizeof(e->fpn), "%s", cs[i].circuit_no);
        snprintf(e->tpn, sizeof(e->tpn), "%s", oth_no);
    }

    /* BFS 连通分量（设备级） */
    long *comp = NULL; size_t nn = 0;
    long *queue = malloc(sizeof(long) * (na ? na : 1)); size_t qh = 0, qt = 0;
    for (size_t i = 0; i < na; i++) if (as[i].asset_id == start_asset) {
        comp = realloc(comp, (nn + 1) * sizeof(long)); comp[nn++] = as[i].asset_id;
        queue[qt++] = as[i].asset_id; break;
    }
    while (qh < qt) {
        long cur = queue[qh++];
        for (size_t e = 0; e < ne; e++) {
            long nbr = -1;
            if (es[e].fa == cur) nbr = es[e].ta;
            else if (es[e].ta == cur) nbr = es[e].fa;
            if (nbr <= 0) continue;
            int seen = 0; for (size_t c = 0; c < nn; c++) if (comp[c] == nbr) { seen = 1; break; }
            if (!seen) { comp = realloc(comp, (nn + 1) * sizeof(long)); comp[nn++] = nbr; queue[qt++] = nbr; }
        }
    }
    free(queue);

    /* nodes：分量内设备（port_count=回路数，供 chainOrient 定向） */
    for (size_t c = 0; c < nn; c++) {
        long aid = comp[c];
        for (size_t i = 0; i < na; i++) if (as[i].asset_id == aid) {
            json_object *n = json_object_new_object();
            json_object_object_add(n, "asset_id", json_object_new_int64(as[i].asset_id));
            json_object_object_add(n, "asset_tag", json_object_new_string(as[i].tag));
            json_object_object_add(n, "ip_address", json_object_new_string(as[i].ip));
            json_object_object_add(n, "device_type_name", json_object_new_string(as[i].dt));
            json_object_object_add(n, "kind", json_object_new_string(as[i].kind));
            json_object_object_add(n, "model_kind", json_object_new_string(as[i].model_kind));
            int cc = 0; for (size_t k = 0; k < nc2; k++) if (cs[k].panel_asset_id == aid) cc++;
            json_object_object_add(n, "port_count", json_object_new_int(cc));
            json_object_array_add(nodes, n);
            break;
        }
    }
    /* links：分量内边 */
    size_t nl = 0;
    for (size_t e = 0; e < ne; e++) {
        int a = 0, b = 0;
        for (size_t c = 0; c < nn; c++) { if (comp[c] == es[e].fa) a = 1; if (comp[c] == es[e].ta) b = 1; }
        if (!a || !b) continue;
        json_object *l = json_object_new_object();
        json_object_object_add(l, "from_asset", json_object_new_int64(es[e].fa));
        json_object_object_add(l, "from_port_id", json_object_new_int64(es[e].fp));
        json_object_object_add(l, "from_port_no", json_object_new_string(es[e].fpn));
        json_object_object_add(l, "from_uplink", json_object_new_int64(es[e].fu));
        json_object_object_add(l, "to_asset", json_object_new_int64(es[e].ta));
        json_object_object_add(l, "to_port_id", json_object_new_int64(es[e].tp));
        json_object_object_add(l, "to_port_no", json_object_new_string(es[e].tpn));
        json_object_object_add(l, "to_uplink", json_object_new_int64(es[e].tu));
        json_object_object_add(l, "link_type", json_object_new_string(es[e].lt));
        json_object_array_add(links, l);
        nl++;
    }

    /* start 回路详情 */
    json_object *s = json_object_new_object();
    json_object_object_add(s, "port_id", json_object_new_int64(cs[start_idx].id));
    json_object_object_add(s, "asset_id", json_object_new_int64(cs[start_idx].panel_asset_id));
    json_object_object_add(s, "port_number", json_object_new_string(cs[start_idx].circuit_no));
    json_object_object_add(s, "link_type", json_object_new_string(cs[start_idx].breaker));
    json_object_object_add(s, "is_uplink", json_object_new_int64(cs[start_idx].is_up));
    for (size_t i = 0; i < na; i++) if (as[i].asset_id == start_asset) {
        json_object_object_add(s, "asset_tag", json_object_new_string(as[i].tag));
        json_object_object_add(s, "ip_address", json_object_new_string(as[i].ip));
        json_object_object_add(s, "device_type_name", json_object_new_string(as[i].dt));
        break;
    }
    json_object_object_add(o, "start", s);

    json_object *end = json_object_new_object();
    json_object_object_add(end, "type", json_object_new_string(nn > 0 ? "ok" : "none"));
    char et[128]; snprintf(et, sizeof(et), "配电链路 %zu 台设备 / %zu 条回路", nn, nl);
    json_object_object_add(end, "text", json_object_new_string(et));
    json_object_object_add(o, "end", end);

    free(cs); free(as); free(es); free(comp);
    return o;
}

/* 自定义组件关联链路：custom_components.peer_asset_id 组成设备间关联图（像端口/回路的链路）。
   从给定组件实例出发双向 BFS，返回与 ports_trace/circuits_trace 同构的 {nodes,links,start,end}，
   前端 renderChain 直接渲染（组件名当「端口号」显示，关联设备像链路两端一样互相可见）。 */
json_object *components_trace(long component_id) {
    json_object *o = json_object_new_object();
    json_object *nodes = json_object_new_array();
    json_object *links = json_object_new_array();
    json_object_object_add(o, "nodes", nodes);
    json_object_object_add(o, "links", links);

    typedef struct { long cid, asset, peer; char name[96]; } cc_t;
    cc_t *ccs = NULL; size_t nc = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db,
            "SELECT id, asset_id, COALESCE(peer_asset_id,0), COALESCE(name,'')"
            " FROM custom_components", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            ccs = realloc(ccs, (nc + 1) * sizeof(*ccs));
            ccs[nc].cid = sqlite3_column_int64(st, 0);
            ccs[nc].asset = sqlite3_column_int64(st, 1);
            ccs[nc].peer = sqlite3_column_int64(st, 2);
            const unsigned char *t = sqlite3_column_text(st, 3);
            snprintf(ccs[nc].name, sizeof(ccs[nc].name), "%s", t ? (const char *)t : "");
            nc++;
        }
        sqlite3_finalize(st);
    }
    long startAsset = 0; int sIdx = -1;
    for (size_t i = 0; i < nc; i++) if (ccs[i].cid == component_id) { startAsset = ccs[i].asset; sIdx = (int)i; break; }
    if (startAsset <= 0) {
        json_object *eo = json_object_new_object();
        json_object_object_add(eo, "type", json_object_new_string("none"));
        json_object_object_add(eo, "text", json_object_new_string("组件不存在"));
        json_object_object_add(o, "end", eo);
        json_object_object_add(o, "start", json_object_new_object());
        free(ccs);
        return o;
    }
    /* 设备级无向边：本组件 → 关联设备（对端组件取该设备上第一个组件实例，仅作显示） */
    typedef struct { long fa, fp, ta, tp; char fn[96], tn[96], lt[96]; } cce_t;
    cce_t *es = NULL; size_t ne = 0;
    for (size_t i = 0; i < nc; i++) {
        if (ccs[i].peer <= 0 || ccs[i].peer == ccs[i].asset) continue;
        long oc = 0; char on[96] = "";
        for (size_t k = 0; k < nc; k++) if (ccs[k].asset == ccs[i].peer) {
            oc = ccs[k].cid; snprintf(on, sizeof(on), "%s", ccs[k].name); break;
        }
        es = realloc(es, (ne + 1) * sizeof(*es));
        es[ne].fa = ccs[i].asset; es[ne].fp = ccs[i].cid;
        es[ne].ta = ccs[i].peer;   es[ne].tp = oc;
        snprintf(es[ne].fn, sizeof(es[ne].fn), "%s", ccs[i].name);
        snprintf(es[ne].tn, sizeof(es[ne].tn), "%s", on);
        snprintf(es[ne].lt, sizeof(es[ne].lt), "%s", ccs[i].name[0] ? ccs[i].name : "组件关联");
        ne++;
    }
    /* BFS 连通分量（设备级） */
    long *comp = NULL; size_t nn = 0;
    /* 队列容量 nc+2 足够：入队前必过 comp[] 去重（下方 seen 检查），且 realloc(comp)
       在入队之前完成，所以「每次弹出一个节点最多入队 1 个新节点」→ 上界 nn+1 ≤ nc+1。
       改动 BFS 去重逻辑或多对端遍历时，请先复核这个不等式。 */
    long *queue = malloc(sizeof(long) * (nc ? nc + 2 : 2)); size_t qh = 0, qt = 0;
    comp = realloc(comp, sizeof(long)); comp[nn++] = startAsset; queue[qt++] = startAsset;
    while (qh < qt) {
        long cur = queue[qh++];
        for (size_t e = 0; e < ne; e++) {
            long nbr = (es[e].fa == cur) ? es[e].ta : (es[e].ta == cur ? es[e].fa : -1);
            if (nbr <= 0) continue;
            int seen = 0; for (size_t c = 0; c < nn; c++) if (comp[c] == nbr) { seen = 1; break; }
            if (!seen) { comp = realloc(comp, (nn + 1) * sizeof(long)); comp[nn++] = nbr; queue[qt++] = nbr; }
        }
    }
    free(queue);
    /* nodes：分量内设备（port_count=该设备的组件关联数，供 chainOrient 定向） */
    for (size_t c = 0; c < nn; c++) {
        long aid = comp[c];
        int cnt = 0; for (size_t e = 0; e < ne; e++) if (es[e].fa == aid || es[e].ta == aid) cnt++;
        sqlite3_stmt *ns = NULL;
        if (sqlite3_prepare_v2(g_db,
                "SELECT a.asset_tag, a.ip_address, COALESCE(dt.name,'')"
                " FROM assets a LEFT JOIN device_types dt ON a.device_type_id=dt.id WHERE a.id=?1",
                -1, &ns, NULL) != SQLITE_OK) continue;
        if (sqlite3_bind_int64(ns, 1, aid) == SQLITE_OK && sqlite3_step(ns) == SQLITE_ROW) {
            const unsigned char *t0 = sqlite3_column_text(ns, 0);
            const unsigned char *t1 = sqlite3_column_text(ns, 1);
            const unsigned char *t2 = sqlite3_column_text(ns, 2);
            json_object *n = json_object_new_object();
            json_object_object_add(n, "asset_id", json_object_new_int64(aid));
            json_object_object_add(n, "asset_tag", json_object_new_string(t0 ? (const char *)t0 : ""));
            json_object_object_add(n, "ip_address", json_object_new_string(t1 ? (const char *)t1 : ""));
            json_object_object_add(n, "device_type_name", json_object_new_string(t2 ? (const char *)t2 : ""));
            json_object_object_add(n, "port_count", json_object_new_int(cnt));
            json_object_array_add(nodes, n);
        }
        sqlite3_finalize(ns);
    }
    /* links：分量内边 */
    size_t nl = 0;
    for (size_t e = 0; e < ne; e++) {
        int a = 0, b = 0;
        for (size_t c = 0; c < nn; c++) { if (comp[c] == es[e].fa) a = 1; if (comp[c] == es[e].ta) b = 1; }
        if (!a || !b) continue;
        json_object *l = json_object_new_object();
        json_object_object_add(l, "from_asset", json_object_new_int64(es[e].fa));
        json_object_object_add(l, "from_port_id", json_object_new_int64(es[e].fp));
        json_object_object_add(l, "from_port_no", json_object_new_string(es[e].fn));
        json_object_object_add(l, "from_uplink", json_object_new_int64(0));
        json_object_object_add(l, "to_asset", json_object_new_int64(es[e].ta));
        json_object_object_add(l, "to_port_id", json_object_new_int64(es[e].tp));
        json_object_object_add(l, "to_port_no", json_object_new_string(es[e].tn));
        json_object_object_add(l, "to_uplink", json_object_new_int64(0));
        json_object_object_add(l, "link_type", json_object_new_string(es[e].lt));
        json_object_array_add(links, l);
        nl++;
    }
    json_object *s = json_object_new_object();
    json_object_object_add(s, "port_id", json_object_new_int64(component_id));
    json_object_object_add(s, "asset_id", json_object_new_int64(startAsset));
    json_object_object_add(s, "port_number", json_object_new_string(sIdx >= 0 ? ccs[sIdx].name : ""));
    json_object_object_add(o, "start", s);
    json_object *end = json_object_new_object();
    json_object_object_add(end, "type", json_object_new_string(nn > 0 ? "ok" : "none"));
    char et[128]; snprintf(et, sizeof(et), "组件关联链路 %zu 台设备 / %zu 条关联", nn, nl);
    json_object_object_add(end, "text", json_object_new_string(et));
    json_object_object_add(o, "end", end);

    free(ccs); free(es); free(comp);
    return o;
}

/* ---------------- inventory (stock) ---------------- */

json_object *inventory_list(void) {
    const char *sql =
        "SELECT i.*, m.name AS manufacturer_name, md.name AS model_name, md.model_no AS model_no,"
        " cs.name AS spec_name, sys.name AS system_name, dt.name AS device_type_name,"
        " st.name AS struct_name"
        " FROM inventory i"
        " LEFT JOIN manufacturers m ON i.manufacturer_id=m.id"
        " LEFT JOIN models md ON i.model_id=md.id"
        " LEFT JOIN cabinet_specs cs ON i.cabinet_spec_id=cs.id"
        " LEFT JOIN systems sys ON i.system_id=sys.id"
        " LEFT JOIN device_types dt ON i.device_type_id=dt.id"
        " LEFT JOIN struct_templates st ON i.struct_id=st.id"
        " ORDER BY i.id DESC";
    const char *cols_all[] = {"id","kind","name","system_id","device_type_id","manufacturer_id",
        "model_id","cabinet_spec_id","quantity","dual_power","poe","notes",
        "created_at","updated_at","struct_id","params","struct_name",
        "manufacturer_name","model_name","model_no","spec_name","system_name","device_type_name"};
    json_object *arr = json_object_new_array();
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) return arr;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        json_object *o = json_object_new_object();
        for (size_t k = 0; k < sizeof(cols_all)/sizeof(cols_all[0]); k++) {
            const char *cn = cols_all[k];
            int idx = -1;
            int n = sqlite3_column_count(stmt);
            for (int j = 0; j < n; j++) { const char *s = sqlite3_column_name(stmt, j); if (s && strcmp(s, cn) == 0) { idx = j; break; } }
            if (idx < 0) continue;
            int t = sqlite3_column_type(stmt, idx);
            if (t == SQLITE_INTEGER) json_object_object_add(o, cn, json_object_new_int64(sqlite3_column_int64(stmt, idx)));
            else if (t == SQLITE_FLOAT) json_object_object_add(o, cn, json_object_new_double(sqlite3_column_double(stmt, idx)));
            else { const unsigned char *s = sqlite3_column_text(stmt, idx); json_object_object_add(o, cn, json_object_new_string(s ? (const char *)s : "")); }
        }
        json_object_array_add(arr, o);
    }
    sqlite3_finalize(stmt);
    return arr;
}

/* Decrease stock and log a movement. */
int inventory_consume(long inventory_id, int qty, long asset_id, long cabinet_id) {
    if (inventory_id <= 0 || qty <= 0) return 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "UPDATE inventory SET quantity=quantity-?1, updated_at=datetime('now','localtime') WHERE id=?2",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, qty);
        sqlite3_bind_int64(st, 2, inventory_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    return 1;
}

/* When creating an asset from stock, inherit the inventory record's
 * manufacturer / model / dual_power / poe so the user need not retype them. */
int inventory_fill_asset(json_object *body) {
    long inv = json_int_field(body, "inventory_id");
    if (inv <= 0) return 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db,
        "SELECT manufacturer_id, model_id, system_id, device_type_id, dual_power, poe FROM inventory WHERE id=?1",
        -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, inv);
        if (sqlite3_step(st) == SQLITE_ROW) {
            long mfr = sqlite3_column_int64(st, 0);
            long mdl = sqlite3_column_int64(st, 1);
            long sys = sqlite3_column_int64(st, 2);
            long dty = sqlite3_column_int64(st, 3);
            long dp = sqlite3_column_int64(st, 4);
            long poe = sqlite3_column_int64(st, 5);
            if (mfr > 0 && json_int_field(body, "manufacturer_id") == 0)
                json_object_object_add(body, "manufacturer_id", json_object_new_int64(mfr));
            if (mdl > 0 && json_int_field(body, "model_id") == 0)
                json_object_object_add(body, "model_id", json_object_new_int64(mdl));
            if (sys > 0 && json_int_field(body, "system_id") == 0)
                json_object_object_add(body, "system_id", json_object_new_int64(sys));
            if (dty > 0 && json_int_field(body, "device_type_id") == 0)
                json_object_object_add(body, "device_type_id", json_object_new_int64(dty));
            if (json_int_field(body, "dual_power") == 0)
                json_object_object_add(body, "dual_power", json_object_new_int64(dp));
            if (json_int_field(body, "poe") == 0)
                json_object_object_add(body, "poe", json_object_new_int64(poe));
        }
        sqlite3_finalize(st);
    }
    return 1;
}

/* Increase stock and log a movement. */
int inventory_add(long inventory_id, int qty) {
    if (inventory_id <= 0 || qty <= 0) return 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "UPDATE inventory SET quantity=quantity+?1, updated_at=datetime('now','localtime') WHERE id=?2",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, qty);
        sqlite3_bind_int64(st, 2, inventory_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    return 1;
}

/* ---------------- assets ---------------- */

/* writable asset columns: both insert and update use this registry */
static const col_def ACOLS[] = {
    {"asset_tag","TEXT",1},{"serial_number","TEXT",1},{"device_type_id","INTEGER",1},
    {"manufacturer_id","INTEGER",1},{"model_id","INTEGER",1},{"location_id","INTEGER",1},
    {"cabinet_id","INTEGER",1},{"rack_unit","TEXT",1},
    {"parent_asset_id","INTEGER",1},
    {"port_number","TEXT",1},{"status","TEXT",1},
    {"power_upstream","TEXT",1},
    {"system_id","INTEGER",1},
    {"dual_power","INTEGER",1},{"poe","INTEGER",1},
    {"ip_address","TEXT",1},{"via_bridge","INTEGER",1},{"is_bridge","INTEGER",1},{"notes","TEXT",1},
    {"struct_id","INTEGER",1},{"params","TEXT",1},
};

/* shared SELECT (joins for display names) + returned column list for assets */
static const char *ASSET_SELECT =
    "SELECT a.*,"
    " dt.name AS device_type_name, m.name AS manufacturer_name,"
    " md.name AS model_name, md.model_no AS model_no,"
    " md.port_template AS model_port_template, md.appearance AS model_appearance,"
    " md.rack_height AS model_rack_height,"
    " COALESCE(dt.rack_mount,1) AS dt_rack_mount,"
    " l.name AS location_name, f.name AS floor_name,"
    " c.name AS cabinet_name,"
    " sys.name AS system_name,"
    " pa.asset_tag AS parent_asset_tag"
    " FROM assets a"
    " LEFT JOIN device_types dt ON a.device_type_id=dt.id"
    " LEFT JOIN manufacturers m ON a.manufacturer_id=m.id"
    " LEFT JOIN models md ON a.model_id=md.id"
    " LEFT JOIN locations l ON a.location_id=l.id"
    " LEFT JOIN floors f ON l.floor_id=f.id"
    " LEFT JOIN cabinets c ON a.cabinet_id=c.id"
    " LEFT JOIN systems sys ON a.system_id=sys.id"
    " LEFT JOIN assets pa ON a.parent_asset_id=pa.id";
static const char *ASSET_COLS[] = {"id","asset_tag","serial_number","device_type_id","manufacturer_id",
    "model_id","location_id","cabinet_id","rack_unit","parent_asset_id","parent_asset_tag","port_number",
    "status","notes",
    "created_at","updated_at","device_type_name","manufacturer_name","model_name","model_no",
    "model_port_template","model_appearance","model_rack_height","dt_rack_mount",
    "location_name","floor_name","cabinet_name",
    "power_upstream",
    "system_id","system_name","dual_power","poe","ip_address","via_bridge","is_bridge","params"};

/* Build a "SELECT ... FROM assets a LEFT JOIN ..." and execute with filters.
 * query is the raw URL query string (may be empty). */
/* 转义 LIKE 模式中的通配符（% _ \），防止用户输入被当成通配符宽匹配（S8 修复）。
   调用方负责外层再包 %...% 并放入 LIKE ? ESCAPE '^' 绑定参数。 */
static void like_escape(const char *in, char *out, size_t n) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 2 < n; i++) {
        char ch = in[i];
        if (ch == '%' || ch == '_' || ch == '^') {
            if (j + 2 < n) out[j++] = '^';
        }
        out[j++] = ch;
    }
    out[j] = 0;
}

json_object *assets_list(const struct mg_str *query, json_object **out) {
    char where[1024] = "";
    int nw = 0;
    long idv[8];
    const char *textv[16];
    int ntext = 0, nint = 0;

    char buf[256];
    const char *keys[] = {"q","device_type_id","manufacturer_id","model_id",
                          "location_id","cabinet_id","status","parent_asset_id",
                          "floor_id","building_id"};
    const char *cols[] = {"q","device_type_id","manufacturer_id","model_id",
                          "location_id","cabinet_id","status","parent_asset_id",
                          "floor_id","building_id"};
    for (int i = 0; i < 10; i++) {
        if (mg_http_get_var(query, keys[i], buf, sizeof(buf)) > 0) {
            const char *col = cols[i];
            if (strcmp(col, "q") == 0) {
                /* search across text columns: 标签/序列/备注/口 + IP + 模型名/型号 + 分类名 */
                strncat(where, nw ? " AND (" : " WHERE (", sizeof(where) - strlen(where) - 1);
                strncat(where, "a.asset_tag LIKE ? ESCAPE '^' OR a.serial_number LIKE ? ESCAPE '^' OR a.notes LIKE ? ESCAPE '^' OR a.port_number LIKE ? ESCAPE '^'"
                               " OR a.ip_address LIKE ? ESCAPE '^' OR md.name LIKE ? ESCAPE '^' OR md.model_no LIKE ? ESCAPE '^' OR dt.name LIKE ? ESCAPE '^'",
                        sizeof(where) - strlen(where) - 1);
                strncat(where, ")", sizeof(where) - strlen(where) - 1);
                nw = 1;
                /* eight params, all same pattern */
                char pat[512];
                char esc[256];
                like_escape(buf, esc, sizeof(esc));
                snprintf(pat, sizeof(pat), "%%%s%%", esc);
                for (int k = 0; k < 8; k++) textv[ntext++] = strdup(pat);
                continue;
            }
            if (strcmp(col, "status") == 0) {
                strncat(where, nw ? " AND " : " WHERE ", sizeof(where) - strlen(where) - 1);
                strncat(where, "a.status=?", sizeof(where) - strlen(where) - 1);
                nw = 1;
                textv[ntext++] = strdup(buf);
                continue;
            }
            /* numeric foreign key */
            strncat(where, nw ? " AND " : " WHERE ", sizeof(where) - strlen(where) - 1);
            if (strcmp(col, "floor_id") == 0) strncat(where, "l.floor_id=?", sizeof(where) - strlen(where) - 1);
            else if (strcmp(col, "building_id") == 0) strncat(where, "f.building_id=?", sizeof(where) - strlen(where) - 1);
            else {
                strncat(where, "a.", sizeof(where) - strlen(where) - 1);
                strncat(where, col, sizeof(where) - strlen(where) - 1);
                strncat(where, "=?", sizeof(where) - strlen(where) - 1);
            }
            nw = 1;
            idv[nint++] = strtol(buf, NULL, 10);
        }
    }

    /* 服务端分页：仅当显式传 limit（>0）才生效；缺省=全量（保持既有调用行为） */
    int limit = 0, offset = 0;
    char lb[32], ob[32];
    if (mg_http_get_var(query, "limit", lb, sizeof(lb)) > 0) limit = atoi(lb);
    if (mg_http_get_var(query, "offset", ob, sizeof(ob)) > 0) offset = atoi(ob);
    if (limit < 0) limit = 0;
    if (offset < 0) offset = 0;

    char full[1700];
    if (limit > 0)
        snprintf(full, sizeof(full), "%s%s ORDER BY a.id DESC LIMIT ? OFFSET ?", ASSET_SELECT, where);
    else
        snprintf(full, sizeof(full), "%s%s ORDER BY a.id DESC", ASSET_SELECT, where);

    json_object *arr = json_object_new_array();
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, full, -1, &stmt, NULL) != SQLITE_OK) {
        if (out) *out = json_reply_error(500, sqlite3_errmsg(g_db));
        for (int k = 0; k < ntext; k++) free((void *)textv[k]);
        return arr;
    }
    int p = 1, ti = 0, ii = 0;
    for (int i = 0; i < 10; i++) {
        if (mg_http_get_var(query, keys[i], buf, sizeof(buf)) > 0) {
            if (strcmp(cols[i], "q") == 0) { for (int k = 0; k < 8; k++) sqlite3_bind_text(stmt, p++, textv[ti++], -1, SQLITE_TRANSIENT); }
            else if (strcmp(cols[i], "status") == 0) { sqlite3_bind_text(stmt, p++, textv[ti++], -1, SQLITE_TRANSIENT); }
            else { sqlite3_bind_int64(stmt, p++, idv[ii++]); }
        }
    }
    if (limit > 0) {
        sqlite3_bind_int64(stmt, p++, limit);
        sqlite3_bind_int64(stmt, p++, offset);
    }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        json_object *o = json_object_new_object();
        /* all asset columns + joined name columns */
        for (size_t k = 0; k < sizeof(ASSET_COLS)/sizeof(ASSET_COLS[0]); k++) {
            const char *cn = ASSET_COLS[k];
            int idx = col_index(stmt, cn);
            if (idx < 0) continue;
            int ctype = sqlite3_column_type(stmt, idx);
            if (ctype == SQLITE_INTEGER)
                json_object_object_add(o, cn, json_object_new_int64(sqlite3_column_int64(stmt, idx)));
            else if (ctype == SQLITE_FLOAT)
                json_object_object_add(o, cn, json_object_new_double(sqlite3_column_double(stmt, idx)));
            else if (ctype == SQLITE_NULL)
                json_object_object_add(o, cn, json_object_new_string(""));
            else {
                const unsigned char *t = sqlite3_column_text(stmt, idx);
                json_object_object_add(o, cn, json_object_new_string(t ? (const char *)t : ""));
            }
        }
        json_object_array_add(arr, o);
    }
    sqlite3_finalize(stmt);
    for (int k = 0; k < ntext; k++) free((void *)textv[k]);
    if (out) *out = NULL;
    return arr;
}

json_object *assets_get(long id) {
    char sql[1600];
    snprintf(sql, sizeof(sql), "%s WHERE a.id=?1", ASSET_SELECT);
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) return NULL;
    sqlite3_bind_int64(stmt, 1, id);
    json_object *o = NULL;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        o = json_object_new_object();
        for (size_t k = 0; k < sizeof(ASSET_COLS)/sizeof(ASSET_COLS[0]); k++) {
            const char *cn = ASSET_COLS[k];
            int idx = col_index(stmt, cn);
            if (idx < 0) continue;
            int ctype = sqlite3_column_type(stmt, idx);
            if (ctype == SQLITE_INTEGER)
                json_object_object_add(o, cn, json_object_new_int64(sqlite3_column_int64(stmt, idx)));
            else if (ctype == SQLITE_FLOAT)
                json_object_object_add(o, cn, json_object_new_double(sqlite3_column_double(stmt, idx)));
            else if (ctype == SQLITE_NULL)
                json_object_object_add(o, cn, json_object_new_string(""));
            else {
                const unsigned char *t = sqlite3_column_text(stmt, idx);
                json_object_object_add(o, cn, json_object_new_string(t ? (const char *)t : ""));
            }
        }
    }
    sqlite3_finalize(stmt);
    return o;
}

/* Generate a unique asset tag when none provided. */
/* 模型决定分类/厂家（「模型作为设备分类的下级」）：选了模型时，其 device_type_id /
   manufacturer_id 强制覆盖资产上的对应值，杜绝「高抛摄像头模型 + 核心交换机分类」矛盾。
   模型无对应值时不动（保留手选）。 */
static void assets_apply_model_attrs(json_object *obj) {
    long model_id = json_int_field(obj, "model_id");
    if (model_id <= 0) return;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "SELECT device_type_id, manufacturer_id FROM models WHERE id=?1",
                            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, model_id);
        if (sqlite3_step(st) == SQLITE_ROW) {
            long dtid = sqlite3_column_int64(st, 0);
            long mid = sqlite3_column_int64(st, 1);
            if (dtid > 0)
                json_object_object_add(obj, "device_type_id", json_object_new_int64(dtid));
            if (mid > 0)
                json_object_object_add(obj, "manufacturer_id", json_object_new_int64(mid));
        }
        sqlite3_finalize(st);
    }
}

int assets_insert(json_object *obj, long *newid, char *err, size_t errlen) {
    /* 序列号非必填（V2）：留空写入 NULL，不再自动生成编号。
       SQLite UNIQUE 允许多个 NULL，避免多台设备留空时撞唯一约束。 */
    const char *provided = json_str_field(obj, "asset_tag");
    if (!provided || !*provided) {
        json_object_object_del(obj, "asset_tag");
        json_object_object_add(obj, "asset_tag", json_object_new_null());
    }
    /* auto-fill device_type / manufacturer from the selected model */
    assets_apply_model_attrs(obj);
    entity_def e = {"assets","id DESC","资产",ACOLS,(int)(sizeof(ACOLS)/sizeof(col_def))};
    int rc = entity_insert(&e, obj, newid, err, errlen);
    if (rc == 0 && newid && *newid > 0) {
        /* 模型带门端子组件时，新资产自动补齐门端子（四门控制器详情显示门端子） */
        assets_ensure_doors(*newid);
    }
    return rc;
}

int assets_update(long id, json_object *obj, char *err, size_t errlen) {
    /* 模型决定分类/厂家：编辑时若改了模型，分类/厂家随模型强制同步（防止矛盾） */
    assets_apply_model_attrs(obj);
    entity_def e = {"assets","id DESC","资产",ACOLS,(int)(sizeof(ACOLS)/sizeof(col_def))};
    int rc = entity_update(&e, id, obj, err, errlen);
    if (rc != 0) return rc;
    /* touch updated_at with a real SQL expression */
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "UPDATE assets SET updated_at=datetime('now','localtime') WHERE id=?1",
                           -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    /* 模型带门端子组件时，编辑保存即补齐缺失门端子（四门控制器显示门端子而非端口） */
    assets_ensure_doors(id);
    return 0;
}

/* 门禁控制器：按门数生成 1..n 号门端子（门位置留空，由用户填写）。参数绑定防注入/一致。 */
/* 通用：按序号批量建"编号型"组件行（门端子/CCD 模块）。表名/列名来自硬编码映射，非用户输入。幂等。 */
static int comp_gen(long asset_id, const char *table, const char *no_col, int n) {
    char sql[256];
    snprintf(sql, sizeof(sql), "INSERT OR IGNORE INTO %s (asset_id, %s) VALUES (?1,?2)", table, no_col);
    int in_txn = !sqlite3_get_autocommit(g_db);   /* S10 */
    if (!in_txn) sqlite3_exec(g_db, "BEGIN", NULL, NULL, NULL);
    int made = 0;
    for (int i = 1; i <= n; i++) {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(g_db, sql, -1, &st, NULL) != SQLITE_OK) {
            if (!in_txn) sqlite3_exec(g_db, "ROLLBACK", NULL, NULL, NULL);
            return -1;
        }
        sqlite3_bind_int64(st, 1, asset_id);
        sqlite3_bind_int(st, 2, i);
        int rc = sqlite3_step(st);
        sqlite3_finalize(st);
        if (rc != SQLITE_DONE) {
            if (!in_txn) sqlite3_exec(g_db, "ROLLBACK", NULL, NULL, NULL);
            return -1;
        }
        made++;
    }
    if (!in_txn) sqlite3_exec(g_db, "COMMIT", NULL, NULL, NULL);
    return made;
}

int doors_gen(long asset_id, int n) {
    return comp_gen(asset_id, "door_terminals", "term_no", n);
}

/* 按模型 components 声明自动补齐"编号型"组件（幂等 OR IGNORE）：
   door_terminal → 门端子 1..N（count_from='door_count' 取门数，或固定 count）；
   ccd_module   → CCD 模块槽位 1..N（固定 count，如 DDC 控制箱 6 模块）。
   资产新增/编辑保存时调用；用户新增四门控制器后详情页即显示门端子，
   新增 DDC 控制箱后即显示 6 个 CCD 模块槽。返回生成的组件行数（0=模型无此类组件）。 */
int assets_ensure_doors(long asset_id) {
    sqlite3_stmt *st = NULL;
    long mid = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT model_id FROM assets WHERE id=?1", -1, &st, NULL) != SQLITE_OK) return 0;
    sqlite3_bind_int64(st, 1, asset_id);
    if (sqlite3_step(st) == SQLITE_ROW) mid = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    if (mid <= 0) return 0;
    char *cmps = NULL;
    if (sqlite3_prepare_v2(g_db, "SELECT components FROM models WHERE id=?1", -1, &st, NULL) != SQLITE_OK) return 0;
    sqlite3_bind_int64(st, 1, mid);
    if (sqlite3_step(st) == SQLITE_ROW) {
        const unsigned char *t = sqlite3_column_text(st, 0);
        if (t) cmps = strdup((const char *)t);   /* finalize 后 column_text 失效 → 复制 */
    }
    sqlite3_finalize(st);
    if (!cmps || !*cmps) { free(cmps); return 0; }
    json_object *arr = json_tokener_parse(cmps);
    free(cmps);
    if (!arr || !json_object_is_type(arr, json_type_array)) { if (arr) json_object_put(arr); return 0; }
    int count = 0, ccd = 0;
    for (size_t i = 0; i < json_object_array_length(arr); i++) {
        json_object *g = json_object_array_get_idx(arr, i);
        const char *type = json_str_field(g, "type");
        if (!type) continue;
        const char *from = json_str_field(g, "count_from");
        int n = 0;
        if (strcmp(type, "door_terminal") == 0) {
            if (from && strcmp(from, "door_count") == 0) {
                long dc = 0;
                if (sqlite3_prepare_v2(g_db, "SELECT door_count FROM models WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
                    sqlite3_bind_int64(st, 1, mid);
                    if (sqlite3_step(st) == SQLITE_ROW) dc = sqlite3_column_int64(st, 0);
                    sqlite3_finalize(st);
                }
                n = (int)dc;
            } else {
                n = (int)json_int_field(g, "count");
            }
            if (n > 0 && comp_gen(asset_id, "door_terminals", "term_no", n) < 0) { json_object_put(arr); return 0; }
            count += n;
        } else if (strcmp(type, "ccd_module") == 0) {
            /* BA 箱体：CCD 模块槽位 1..N（数量固定，如 DDC 控制箱 6 模块） */
            n = (int)json_int_field(g, "count");
            if (n > 0 && comp_gen(asset_id, "ccd_modules", "slot_no", n) < 0) { json_object_put(arr); return 0; }
            ccd += n;
        } else if (strcmp(type, "custom_component") == 0) {
            /* 自定义组件：模型里填 名称+参数+数量 → 资产保存时按数量生成 N 个实例（各带同名，
               参数在添加资产时逐实例填，由 assets_apply_component_params 写入）。 */
            const char *nm = json_str_field(g, "name");
            const char *par = json_str_field(g, "params");
            if (!nm || !*nm) continue;
            n = (int)json_int_field(g, "count");
            if (n < 1) n = 1;
            if (n > 512) n = 512;
            /* 幂等：同名实例已存在的不再重复生成（assets_ensure_doors 在新增/编辑保存都会跑）。
               已知边界：模型把组件「改名」后旧名实例只增不删（幂等键是 asset_id+name），
               详情会显示「已装 N」多于声明数；如需收敛要按 asset_id+name 主动清理，
               目前不做（避免误删用户手填过的实例）。 */
            int have = 0;
            sqlite3_stmt *cst = NULL;
            if (sqlite3_prepare_v2(g_db,
                    "SELECT COUNT(*) FROM custom_components WHERE asset_id=?1 AND name=?2",
                    -1, &cst, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(cst, 1, asset_id);
                sqlite3_bind_text(cst, 2, nm, -1, SQLITE_TRANSIENT);
                if (sqlite3_step(cst) == SQLITE_ROW) have = (int)sqlite3_column_int(cst, 0);
                sqlite3_finalize(cst);
            }
            const char *ins =
                "INSERT INTO custom_components (asset_id, name, params, count, notes)"
                " VALUES (?1, ?2, ?3, 1, '')";
            sqlite3_stmt *ist = NULL;
            if (have < n &&
                sqlite3_prepare_v2(g_db, ins, -1, &ist, NULL) == SQLITE_OK) {
                for (int k = have + 1; k <= n; k++) {
                    sqlite3_bind_int64(ist, 1, asset_id);
                    sqlite3_bind_text(ist, 2, nm, -1, SQLITE_TRANSIENT);
                    sqlite3_bind_text(ist, 3, par ? par : "", -1, SQLITE_TRANSIENT);
                    int rc = sqlite3_step(ist);
                    if (rc != SQLITE_DONE) { sqlite3_finalize(ist); json_object_put(arr); return 0; }
                    sqlite3_reset(ist);
                }
                sqlite3_finalize(ist);
            }
            count += n;
        }
    }
    json_object_put(arr);
    return count + ccd;
}

int assets_delete(long id, char *err, size_t errlen) {
    entity_def e = {"assets","id DESC","资产",NULL,0};
    int rc = entity_delete(&e, id, err, errlen);
    if (rc != 0) return rc;
    /* 光模块删除：本机器的模块 + 对端端口上的模块（链路断了，两端的模块都拆掉）。
       必须在下面清空 peer_asset_id 之前做，否则认不出对端是谁。
       项目无库存：下线即删记录，不保留「在库」历史。 */
    {
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(g_db,
                "DELETE FROM sfp_modules"
                " WHERE asset_id=?1 OR port_id IN (SELECT id FROM ports WHERE peer_asset_id=?1)",
                -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, id);
            sqlite3_step(st);
            sqlite3_finalize(st);
        }
    }
    /* delete succeeded -> clean up dangling peer references left on other
       assets' ports (their LEFT JOINs would otherwise show a dead link) */
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db,
            "UPDATE ports SET peer_asset_id=NULL, connected_to='', updated_at=datetime('now','localtime')"
            " WHERE peer_asset_id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    /* 回路对端引用清理（与端口同策略）：circuits_after_save 会把对端回路的
       peer_asset_id 镜像成被删设备；删设备后不置空 → 配电拓扑悬空「#id」。 */
    {
        sqlite3_stmt *cs = NULL;
        if (sqlite3_prepare_v2(g_db,
                "UPDATE circuits SET peer_asset_id=NULL, peer_circuit_id=NULL,"
                " updated_at=datetime('now','localtime') WHERE peer_asset_id=?1",
                -1, &cs, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(cs, 1, id);
            sqlite3_step(cs);
            sqlite3_finalize(cs);
        }
    }
    /* 删光模块后端口仍挂 module_inventory_id，下次 port_sfp_sync 会重复插模块 → 置 0。 */
    sqlite3_exec(g_db,
        "UPDATE ports SET module_inventory_id=0"
        " WHERE module_inventory_id NOT IN (SELECT id FROM sfp_modules)",
        NULL, NULL, NULL);
    sqlite3_exec(g_db,
        "UPDATE ports SET peer_port_id=NULL"
        " WHERE peer_port_id IS NOT NULL AND peer_port_id NOT IN (SELECT id FROM ports)",
        NULL, NULL, NULL);
    /* 自定义组件的「关联设备」同样会悬空：设备删了，别处组件还指着它 → 置 0。 */
    {
        sqlite3_stmt *cc = NULL;
        if (sqlite3_prepare_v2(g_db,
                "UPDATE custom_components SET peer_asset_id=0, updated_at=datetime('now','localtime')"
                " WHERE peer_asset_id=?1", -1, &cc, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(cc, 1, id);
            sqlite3_step(cc);
            sqlite3_finalize(cc);
        }
    }
    /* 删除的是容器（弱电箱/配电箱/机柜型资产）：箱内设备解除容器引用，避免 parent_asset_id 悬空
       （这些设备退回「柜外/未入箱」，不随容器一起消失）。 */
    {
        sqlite3_stmt *pt = NULL;
        if (sqlite3_prepare_v2(g_db, "UPDATE assets SET parent_asset_id=NULL, rack_unit='' WHERE parent_asset_id=?1", -1, &pt, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(pt, 1, id);
            sqlite3_step(pt);
            sqlite3_finalize(pt);
        }
    }
    /* circuits/disks/zone_terminals 的外键未声明 ON DELETE CASCADE（历史遗留，
       且 ensure_column 补列加不了外键），显式清理，避免删资产后留孤儿行。
       door_terminals/ccd_modules/sensors 虽声明了 ON DELETE CASCADE，仍显式清理：
       与 disks/zone_terminals 同策略，不依赖 PRAGMA foreign_keys 的运行期状态。 */
    const struct { const char *tbl, *col; } child[] = {
        {"circuits", "panel_asset_id"}, {"disks", "asset_id"}, {"zone_terminals", "asset_id"},
        {"door_terminals", "asset_id"}, {"ccd_modules", "asset_id"}, {"sensors", "asset_id"},
        {"custom_components", "asset_id"}, {"ports", "asset_id"},
    };
    for (int i = 0; i < (int)(sizeof(child)/sizeof(child[0])); i++) {
        char sql[192];
        sqlite3_stmt *ct = NULL;
        snprintf(sql, sizeof(sql), "DELETE FROM %s WHERE %s=?1", child[i].tbl, child[i].col);
        if (sqlite3_prepare_v2(g_db, sql, -1, &ct, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(ct, 1, id);
            sqlite3_step(ct);
            sqlite3_finalize(ct);
        }
    }
    return 0;
}

/* Auto-generate N ports for a device (e.g. a 24-port switch). */
int assets_gen_ports(long asset_id, int count, int sfp) {
    if (count <= 0) return 0;
    if (sfp < 0) sfp = 0;
    if (sfp > count) sfp = count;
    int in_txn = !sqlite3_get_autocommit(g_db);   /* S10：外层已有事务则不嵌套 */
    if (!in_txn) sqlite3_exec(g_db, "BEGIN", NULL, NULL, NULL);
    int made = 0, fail = 0;
    for (int i = 1; i <= count; i++) {
        char pn[16];
        snprintf(pn, sizeof(pn), "%d", i);
        int is_fiber = (i > count - sfp);   /* last `sfp` ports are optical */
        sqlite3_stmt *st = NULL;
        if (sqlite3_prepare_v2(g_db,
            "INSERT OR IGNORE INTO ports (asset_id, port_number, status, link_type) VALUES (?1,?2,'空闲',?3)",
            -1, &st, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(st, 1, asset_id);
            sqlite3_bind_text(st, 2, pn, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, is_fiber ? "光纤" : "网线", -1, SQLITE_TRANSIENT);
            if (sqlite3_step(st) == SQLITE_DONE) made++;
            else fail = 1;
            sqlite3_finalize(st);
        } else fail = 1;
    }
    if (fail) { if (!in_txn) sqlite3_exec(g_db, "ROLLBACK", NULL, NULL, NULL); return -1; }
    if (!in_txn) sqlite3_exec(g_db, "COMMIT", NULL, NULL, NULL);
    return made;
}

/* 组件实例参数：把「添加资产」时逐实例填的参数写入组件子表。
   json_text = [{"type":"door_terminal","n":1,"params":"1楼大门"}, ...]
   类型映射：door_terminal→door_terminals.door_name、disk→disks.model、
   zone_terminal→zone_terminals.name、ccd_module→ccd_modules.name、
   sensor→sensors.name、custom_component→custom_components.params。
   子表实例由 assets_ensure_doors 按模型 components 先生成，这里只按序号补参数。 */
int assets_apply_component_params(long asset_id, const char *json_text) {
    json_object *arr = json_tokener_parse(json_text ? json_text : "[]");
    if (!arr || !json_object_is_type(arr, json_type_array)) { if (arr) json_object_put(arr); return -1; }
    const struct { const char *type, *sql; } map[] = {
        { "door_terminal", "UPDATE door_terminals SET door_name=?3 WHERE asset_id=?1 AND term_no=?2" },
        { "disk",          "UPDATE disks SET model=?3 WHERE asset_id=?1 AND slot_no=?2" },
        { "zone_terminal", "UPDATE zone_terminals SET name=?3 WHERE asset_id=?1 AND zone_no=?2" },
        { "ccd_module",    "UPDATE ccd_modules SET name=?3 WHERE asset_id=?1 AND slot_no=?2" },
        { "sensor",        "UPDATE sensors SET name=?3 WHERE asset_id=?1 AND sensor_no=?2" },
    };
    int bad = 0;
    for (size_t i = 0; i < json_object_array_length(arr); i++) {
        json_object *o = json_object_array_get_idx(arr, i);
        if (!json_object_is_type(o, json_type_object)) continue;
        const char *type = json_str_field(o, "type");
        const char *par = json_str_field(o, "params");
        int idx = (int)json_int_field(o, "n");
        if (!type || !par || !*par || idx < 1) continue;
        if (strcmp(type, "custom_component") == 0) {
            /* 自定义组件无序号列。定位键与 assets_ensure_doors 的幂等键同源（asset_id+name）：
               前端逐实例传 name，参数才落在「同名组件的第 idx 个实例」上；
               人工删掉一部分同名实例再保存时也不会错位到别的组件。
               缺 name（旧客户端/直写 API）退回本设备全部实例按 rowid 顺序。
               UPDATE...ORDER BY...LIMIT 需 SQLITE_ENABLE_UPDATE_DELETE_LIMIT，
               这里改为先 SELECT rowid 再按 rowid 精确更新。 */
            const char *nm = json_str_field(o, "name");
            int has_nm = !!(nm && *nm);
            char qsql[256];
            snprintf(qsql, sizeof(qsql),
                     "SELECT rowid FROM custom_components WHERE asset_id=?1%s"
                     " ORDER BY rowid LIMIT 1 OFFSET ?%d",
                     has_nm ? " AND name=?2" : "", has_nm ? 3 : 2);
            sqlite3_stmt *qst = NULL;
            if (sqlite3_prepare_v2(g_db, qsql, -1, &qst, NULL) != SQLITE_OK) { bad = 1; break; }
            sqlite3_bind_int64(qst, 1, asset_id);
            if (has_nm) sqlite3_bind_text(qst, 2, nm, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(qst, has_nm ? 3 : 2, idx - 1);
            long rid = 0;
            if (sqlite3_step(qst) == SQLITE_ROW) rid = sqlite3_column_int64(qst, 0);
            sqlite3_finalize(qst);
            if (rid <= 0) continue;
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(g_db,
                    "UPDATE custom_components SET params=?1 WHERE rowid=?2 AND asset_id=?3",
                    -1, &st, NULL) != SQLITE_OK) { bad = 1; break; }
            sqlite3_bind_text(st, 1, par, -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(st, 2, rid);
            sqlite3_bind_int64(st, 3, asset_id);
            int rc = sqlite3_step(st);
            sqlite3_finalize(st);
            if (rc != SQLITE_DONE) bad = 1;
            continue;
        }
        for (size_t k = 0; k < sizeof(map) / sizeof(map[0]); k++) {
            if (strcmp(type, map[k].type) != 0) continue;
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(g_db, map[k].sql, -1, &st, NULL) != SQLITE_OK) { bad = 1; break; }
            sqlite3_bind_int64(st, 1, asset_id);
            sqlite3_bind_int(st, 2, idx);
            sqlite3_bind_text(st, 3, par, -1, SQLITE_TRANSIENT);
            int rc = sqlite3_step(st);
            sqlite3_finalize(st);
            if (rc != SQLITE_DONE) bad = 1;
        }
        if (bad) break;
    }
    json_object_put(arr);
    return bad ? -1 : 0;
}

/* 按型号接口布局模板生成端口/端子（块10：接口类别 kind）。
   template JSON 形如：
   [{"kind":"net","role":"down","media":"光纤","count":24,"label":"SFP光口"},
    {"kind":"door","count":4,"label":"门禁端子"},
    {"kind":"video","count":9,"label":"视频输出"}]
   kind 缺省 = "net"（旧模板零改动）。
   规则：net → 建 ports 行（端口号 1..N 连续，role: down=0/up=1，media: 光纤/网线/无线）；
        door → 建 door_terminals 行（端子=门 1:1，term_no=组内序号，可后填门名）；
        其余类别（video/audio/wireless/alarm/power/io）→ 只在面板图显示，不建行（用户拍板）。 */
int assets_gen_ports_template(long asset_id, const char *tpl) {
    if (!tpl || !*tpl) return 0;
    json_object *arr = json_tokener_parse(tpl);
    if (!arr || !json_object_is_type(arr, json_type_array)) {
        if (arr) json_object_put(arr);
        return 0;
    }
    int in_txn = !sqlite3_get_autocommit(g_db);   /* S10 */
    if (!in_txn) sqlite3_exec(g_db, "BEGIN", NULL, NULL, NULL);
    int made = 0, num = 1, fail = 0;
    size_t n = json_object_array_length(arr);
    for (size_t i = 0; i < n; i++) {
        json_object *g = json_object_array_get_idx(arr, i);
        const char *kind = json_str_field(g, "kind");
        const char *role = json_str_field(g, "role");
        const char *media = json_str_field(g, "media");
        const char *label = json_str_field(g, "label");
        int count = (int)json_int_field(g, "count");
        if (count <= 0) continue;
        if (kind && *kind && strcmp(kind, "net") != 0) {
            /* 非网络口：端子建门表，其余类别只画图不建行 */
            if (strcmp(kind, "door") == 0) {
                for (int k = 1; k <= count; k++) {
                    sqlite3_stmt *st = NULL;
                    if (sqlite3_prepare_v2(g_db,
                        "INSERT OR IGNORE INTO door_terminals (asset_id, term_no, door_name) VALUES (?1,?2,'')",
                        -1, &st, NULL) == SQLITE_OK) {
                        sqlite3_bind_int64(st, 1, asset_id);
                        sqlite3_bind_int(st, 2, k);
                        if (sqlite3_step(st) != SQLITE_DONE) fail = 1;
                        sqlite3_finalize(st);
                    } else fail = 1;
                }
                made += count;
            }
            continue;
        }
        int uplink = (role && strcmp(role, "up") == 0) ? 1 : 0;
        const char *lt = (media && *media) ? media : "网线";
        for (int k = 0; k < count; k++) {
            char pn[16], lb[128];
            snprintf(pn, sizeof(pn), "%d", num);
            if (label && *label) snprintf(lb, sizeof(lb), "%s%d", label, num);
            else lb[0] = 0;
            sqlite3_stmt *st = NULL;
            if (sqlite3_prepare_v2(g_db,
                "INSERT OR IGNORE INTO ports (asset_id, port_number, status, link_type, is_uplink, port_label) VALUES (?1,?2,'空闲',?3,?4,?5)",
                -1, &st, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(st, 1, asset_id);
                sqlite3_bind_text(st, 2, pn, -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 3, lt, -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(st, 4, uplink);
                sqlite3_bind_text(st, 5, lb, -1, SQLITE_TRANSIENT);
                if (sqlite3_step(st) == SQLITE_DONE) made++;
                else fail = 1;
                sqlite3_finalize(st);
            } else fail = 1;
            num++;
        }
    }
    if (fail) { if (!in_txn) sqlite3_exec(g_db, "ROLLBACK", NULL, NULL, NULL); json_object_put(arr); return -1; }
    if (!in_txn) sqlite3_exec(g_db, "COMMIT", NULL, NULL, NULL);
    json_object_put(arr);
    return made;
}

/* current module_inventory_id on a port (0 if none) */
long port_module_inventory(long port_id) {
    sqlite3_stmt *st = NULL;
    long v = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT module_inventory_id FROM ports WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return v;
}

/* peer_asset_id of a port (0 if none) */
long port_peer_asset(long port_id) {
    sqlite3_stmt *st = NULL;
    long v = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT peer_asset_id FROM ports WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, port_id);
        if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return v;
}

/* ---------- port-link <-> stock sync for the linked (peer) device ---------- */

/* inventory_id of an asset (0 if not from stock) */
long asset_inventory(long asset_id) {
    sqlite3_stmt *st = NULL;
    long v = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT inventory_id FROM assets WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, asset_id);
        if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return v;
}

/* inventory_id of a cabinet (0 if not from stock) */
long cabinet_inventory(long cabinet_id) {
    sqlite3_stmt *st = NULL;
    long v = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT inventory_id FROM cabinets WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, cabinet_id);
        if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return v;
}

/* module_inventory_id values installed on an asset's ports (stock held inside the
   device). Returns a malloc'd array (caller frees); *n=0 => NULL. Used to give the
   modules back when the asset is deleted (its ports cascade away). */
long *asset_port_modules(long asset_id, int *n) {
    *n = 0;
    long *arr = NULL;
    int cap = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db,
            "SELECT module_inventory_id FROM ports WHERE asset_id=?1 AND module_inventory_id>0",
            -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, asset_id);
        while (sqlite3_step(st) == SQLITE_ROW) {
            if (*n == cap) {
                cap = cap ? cap * 2 : 8;
                long *p = realloc(arr, (size_t)cap * sizeof(long));
                if (!p) break;
                arr = p;
            }
            arr[(*n)++] = sqlite3_column_int64(st, 0);
        }
        sqlite3_finalize(st);
    }
    return arr;
}

/* how many ports still reference this asset as their peer */
static int asset_peer_refs(long asset_id) {
    sqlite3_stmt *st = NULL;
    int v = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT COUNT(*) FROM ports WHERE peer_asset_id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, asset_id);
        if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    return v;
}

int asset_port_consumed(long asset_id) {
    sqlite3_stmt *st = NULL;
    int v = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT port_consumed FROM assets WHERE id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, asset_id);
        if (sqlite3_step(st) == SQLITE_ROW) v = sqlite3_column_int(st, 0);
        sqlite3_finalize(st);
    }
    return v;
}

static void asset_set_port_consumed(long asset_id, int v) {
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "UPDATE assets SET port_consumed=?1 WHERE id=?2", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, v);
        sqlite3_bind_int64(st, 2, asset_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

/* when a device is linked onto a port (上线): consume its stock once */
void asset_inventory_consume_on_link(long asset_id) {
    if (asset_id <= 0) return;
    long inv = asset_inventory(asset_id);
    if (inv > 0 && !asset_port_consumed(asset_id)) {
        inventory_consume(inv, 1, asset_id, 0);
        asset_set_port_consumed(asset_id, 1);
    }
}

/* when a device is unlinked from a port (下线): return its stock.
   Guard: only when NO other port still references the device (multi-homed
   devices stay consumed until the last link is gone). */
void asset_inventory_return_on_unlink(long asset_id) {
    if (asset_id <= 0) return;
    long inv = asset_inventory(asset_id);
    if (inv > 0 && asset_port_consumed(asset_id)) {
        if (asset_peer_refs(asset_id) > 0) return;   /* still linked elsewhere */
        inventory_add(inv, 1);
        asset_set_port_consumed(asset_id, 0);
    }
}

/* record the IP address of a device (set when a camera is brought online) */
void asset_set_ip(long asset_id, const char *ip) {
    if (asset_id <= 0) return;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "UPDATE assets SET ip_address=?1 WHERE id=?2", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, ip ? ip : "", -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(st, 2, asset_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

/* cabinet deleted -> devices fall back to "at location, not in a cabinet"
   (otherwise they dangle on a missing cabinet and show up nowhere) */
void assets_clear_cabinet(long cabinet_id) {
    if (cabinet_id <= 0) return;
    sqlite3_stmt *st = NULL;
    /* 同时清 rack_unit：删柜后设备回「未上架」，U 位不残留（否则详情仍显示「柜内 Uxx」） */
    if (sqlite3_prepare_v2(g_db, "UPDATE assets SET cabinet_id=NULL, rack_unit='' WHERE cabinet_id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, cabinet_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

/* 删安装位置：资产脱离该位置（assets.location_id 建表时未声明 REFERENCES，
   ensure_column 补列加不了 FK → 显式清理，不依赖 PRAGMA foreign_keys 运行态）。
   机柜 cabinets.location_id 有 FK ON DELETE SET NULL，已自动处理。 */
void assets_clear_location(long location_id) {
    if (location_id <= 0) return;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, "UPDATE assets SET location_id=NULL WHERE location_id=?1", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(st, 1, location_id);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
}

json_object *assets_stats(void) {
    json_object *o = json_object_new_object();
    sqlite3_stmt *stmt = NULL;
    long total = 0;
    if (sqlite3_prepare_v2(g_db, "SELECT COUNT(*) FROM assets", -1, &stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) total = sqlite3_column_int64(stmt, 0);
        sqlite3_finalize(stmt);
    }
    json_object_object_add(o, "total", json_object_new_int64(total));

    /* by status */
    json_object *by_status = json_object_new_object();
    const char *statuses[] = {"在库","在用","维修","报废","备用"};
    if (sqlite3_prepare_v2(g_db, "SELECT status, COUNT(*) FROM assets GROUP BY status", -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const unsigned char *s = sqlite3_column_text(stmt, 0);
            json_object_object_add(by_status, s ? (const char *)s : "",
                                   json_object_new_int64(sqlite3_column_int64(stmt, 1)));
        }
        sqlite3_finalize(stmt);
    }
    for (size_t i = 0; i < sizeof(statuses)/sizeof(statuses[0]); i++) {
        json_object *v = NULL;
        if (!json_object_object_get_ex(by_status, statuses[i], &v))
            json_object_object_add(by_status, statuses[i], json_object_new_int64(0));
    }
    json_object_object_add(o, "by_status", by_status);

    /* by device type（is_bridge=1 的网桥资产强制归「网桥」，不再按已删的类目/未分类计） */
    json_object *by_type = json_object_new_array();
    if (sqlite3_prepare_v2(g_db,
        "SELECT CASE WHEN a.is_bridge=1 THEN '网桥' ELSE COALESCE(dt.name,'未分类') END AS t, "
        "COUNT(*) AS c FROM assets a "
        "LEFT JOIN device_types dt ON a.device_type_id=dt.id GROUP BY t ORDER BY c DESC LIMIT 10",
        -1, &stmt, NULL) == SQLITE_OK) {
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            json_object *it = json_object_new_object();
            json_object_object_add(it, "type", json_object_new_string((const char *)sqlite3_column_text(stmt, 0)));
            json_object_object_add(it, "count", json_object_new_int64(sqlite3_column_int64(stmt, 1)));
            json_object_array_add(by_type, it);
        }
        sqlite3_finalize(stmt);
    }
    json_object_object_add(o, "by_type", by_type);
    return o;
}

/* ---------- 全局搜索：资产 / 库存 / 机柜 / 端口 ----------
   /api/search?q=...  跨四类记录做 %q% 模糊匹配，命中任一字段即返回。
   每个来源一条 SQL，第一列固定是 id，列名由 keys 指定（id/_id 输出为整数）。 */
struct search_src {
    const char *sql;
    const char *type;
    const char *const *keys;
    int ncol;
};

static const char *K_SEARCH_ASSET[] = {
    "id", "asset_tag", "ip_address", "status", "serial_number", "system_name",
    "device_type_name", "manufacturer_name", "model_name", "model_no",
    "location_name", "floor_name", "building_name",
};
static const char *K_SEARCH_CABINET[] = {
    "id", "name", "description", "location_name", "floor_name", "building_name",
};
static const char *K_SEARCH_PORT[] = {
    "id", "asset_id", "port_number", "port_label", "asset_tag",
};



static void search_exec(const struct search_src *s, const char *pat, int limit, json_object *arr)
{
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(g_db, s->sql, -1, &st, NULL) != SQLITE_OK) return;
    int nb = 0;
    for (const char *p = s->sql; *p; p++) if (*p == '?') nb++;
    /* 前 nb-1 个 ? 是 LIKE 参数（绑 pat），最后一个 ? 是 LIMIT（绑剩余额度） */
    for (int i = 1; i <= nb; i++) {
        if (i == nb) sqlite3_bind_int(st, i, limit > 0 ? limit : 200);
        else sqlite3_bind_text(st, i, pat, -1, SQLITE_TRANSIENT);
    }
    while (sqlite3_step(st) == SQLITE_ROW) {
        json_object *o = json_object_new_object();
        json_object_object_add(o, "type", json_object_new_string(s->type));
        for (int i = 0; i < s->ncol; i++) {
            const char *k = s->keys[i];
            const unsigned char *t = sqlite3_column_text(st, i);
            const char *v = t ? (const char *)t : "";
            if (strcmp(k, "id") == 0 || strstr(k, "_id") != NULL)
                json_object_object_add(o, k, json_object_new_int64(strtol(v, NULL, 10)));
            else
                json_object_object_add(o, k, json_object_new_string(v));
        }
        json_object_array_add(arr, o);
    }
    sqlite3_finalize(st);
}

/* q: 原始关键词（可含 %/_ 则转义由调用方处理）；limit<=0 时用默认上限 */
json_object *search_all(const char *q, int limit)
{
    json_object *arr = json_object_new_array();
    if (!q || !*q) return arr;
    char pat[1024];
    char esc[512];
    like_escape(q, esc, sizeof(esc));
    snprintf(pat, sizeof(pat), "%%%s%%", esc);

    /* 纯数字查询（如「38」）：只按名称/编号匹配（标签/IP/型号/备注/端口/分类…），
       不匹配层级位置（位置/楼层/楼栋）——否则名字带「37层」的设备因装在38层
       混入「38」的搜索结果。带「层/栋/F」等字符（如「38层」）时仍按位置匹配，
       想搜该层全部设备就输「38层」。 */
    int numeric = 1;
    for (const char *p = q; *p; p++)
        if (*p < '0' || *p > '9') { numeric = 0; break; }

    static const char *SQL_ASSET_FULL =
            "SELECT a.id, a.asset_tag, a.ip_address, a.status, a.serial_number,"
            " sys.name, dt.name, m.name, md.name, md.model_no, l.name, fl.name, b.name"
            " FROM assets a"
            " LEFT JOIN systems sys ON a.system_id=sys.id"
            " LEFT JOIN device_types dt ON a.device_type_id=dt.id"
            " LEFT JOIN manufacturers m ON a.manufacturer_id=m.id"
            " LEFT JOIN models md ON a.model_id=md.id"
            " LEFT JOIN locations l ON a.location_id=l.id"
            /* 层级名（楼层/楼栋）也参与匹配：用户习惯按「1栋」「38F」搜 */
            " LEFT JOIN floors fl ON l.floor_id=fl.id"
            " LEFT JOIN buildings b ON fl.building_id=b.id"
            " WHERE a.asset_tag LIKE ? ESCAPE '^' OR a.ip_address LIKE ? ESCAPE '^' OR a.serial_number LIKE ? ESCAPE '^'"
            " OR a.notes LIKE ? ESCAPE '^' OR a.port_number LIKE ? ESCAPE '^'"
            " OR a.status LIKE ? ESCAPE '^'"
            " OR sys.name LIKE ? ESCAPE '^' OR dt.name LIKE ? ESCAPE '^' OR m.name LIKE ? ESCAPE '^'"
            " OR md.name LIKE ? ESCAPE '^' OR md.model_no LIKE ? ESCAPE '^' OR l.name LIKE ? ESCAPE '^'"
            " OR fl.name LIKE ? ESCAPE '^' OR b.name LIKE ? ESCAPE '^'"
            " ORDER BY a.id DESC LIMIT ?";
    static const char *SQL_ASSET_NUM =
            "SELECT a.id, a.asset_tag, a.ip_address, a.status, a.serial_number,"
            " sys.name, dt.name, m.name, md.name, md.model_no, l.name, fl.name, b.name"
            " FROM assets a"
            " LEFT JOIN systems sys ON a.system_id=sys.id"
            " LEFT JOIN device_types dt ON a.device_type_id=dt.id"
            " LEFT JOIN manufacturers m ON a.manufacturer_id=m.id"
            " LEFT JOIN models md ON a.model_id=md.id"
            " LEFT JOIN locations l ON a.location_id=l.id"
            " LEFT JOIN floors fl ON l.floor_id=fl.id"
            " LEFT JOIN buildings b ON fl.building_id=b.id"
            " WHERE a.asset_tag LIKE ? ESCAPE '^' OR a.ip_address LIKE ? ESCAPE '^' OR a.serial_number LIKE ? ESCAPE '^'"
            " OR a.notes LIKE ? ESCAPE '^' OR a.port_number LIKE ? ESCAPE '^'"
            " OR a.status LIKE ? ESCAPE '^'"
            " OR sys.name LIKE ? ESCAPE '^' OR dt.name LIKE ? ESCAPE '^' OR m.name LIKE ? ESCAPE '^'"
            " OR md.name LIKE ? ESCAPE '^' OR md.model_no LIKE ? ESCAPE '^'"
            " ORDER BY a.id DESC LIMIT ?";
    static const char *SQL_CAB_FULL =
            "SELECT c.id, c.name, c.description, l.name, fl.name, b.name"
            " FROM cabinets c"
            " LEFT JOIN locations l ON c.location_id=l.id"
            " LEFT JOIN floors fl ON l.floor_id=fl.id"
            " LEFT JOIN buildings b ON fl.building_id=b.id"
            " WHERE c.name LIKE ? ESCAPE '^' OR c.description LIKE ? ESCAPE '^'"
            " OR l.name LIKE ? ESCAPE '^' OR fl.name LIKE ? ESCAPE '^' OR b.name LIKE ? ESCAPE '^'"
            " ORDER BY c.id LIMIT ?";
    static const char *SQL_CAB_NUM =
            "SELECT c.id, c.name, c.description, l.name, fl.name, b.name"
            " FROM cabinets c"
            " LEFT JOIN locations l ON c.location_id=l.id"
            " LEFT JOIN floors fl ON l.floor_id=fl.id"
            " LEFT JOIN buildings b ON fl.building_id=b.id"
            " WHERE c.name LIKE ? ESCAPE '^' OR c.description LIKE ? ESCAPE '^'"
            " ORDER BY c.id LIMIT ?";

    static struct search_src srcs[] = {
        {
            NULL, /* 运行时按 numeric 选择 FULL/NUM（见下） */
            "asset", K_SEARCH_ASSET, (int)(sizeof(K_SEARCH_ASSET) / sizeof(K_SEARCH_ASSET[0])),
        },
        /* 机柜：按柜名/描述/所在位置搜（README 承诺「跨资产/机柜/端口」；
           只搜资产时「服务器机柜」等柜名 0 命中）。命中项点击进机柜 U 位图视图。 */
        {
            NULL, /* 运行时按 numeric 选择 FULL/NUM（见下） */
            "cabinet", K_SEARCH_CABINET, (int)(sizeof(K_SEARCH_CABINET) / sizeof(K_SEARCH_CABINET[0])),
        },
        /* 端口：按端口号/标签搜（点条目进对应设备详情）。
           不按资产编号匹配——资产源已返回该设备，避免一台设备的几十个端口刷屏。 */
        {
            "SELECT p.id, p.asset_id, p.port_number, p.port_label, a.asset_tag"
            " FROM ports p JOIN assets a ON p.asset_id=a.id"
            " WHERE p.port_number LIKE ? ESCAPE '^' OR p.port_label LIKE ? ESCAPE '^'"
            " ORDER BY p.id LIMIT ?",
            "port", K_SEARCH_PORT, (int)(sizeof(K_SEARCH_PORT) / sizeof(K_SEARCH_PORT[0])),
        },
    };

    /* 静态数组只初始化一次：每次调用都按本次查询重新选择 SQL（纯数字→不匹配层级位置） */
    srcs[0].sql = numeric ? SQL_ASSET_NUM : SQL_ASSET_FULL;
    srcs[1].sql = numeric ? SQL_CAB_NUM : SQL_CAB_FULL;

    if (limit <= 0) limit = 200;
    for (size_t i = 0; i < sizeof(srcs) / sizeof(srcs[0]); i++) {
        if ((int)json_object_array_length(arr) >= limit) break;
        /* 剩余额度作为本源的 LIMIT，实现 /api/search?limit=N 真正生效 */
        search_exec(&srcs[i], pat, limit - (int)json_object_array_length(arr), arr);
    }
    return arr;
}

/* ---------- CSV export (multi-section, single file) ---------- */

/* append raw text, growing buffer; returns 0 on OOM */
static int csv_append(char **out, size_t *cap, size_t *len, const char *s) {
    size_t n = strlen(s);
    size_t need = *len + n + 1;
    if (need > *cap) {
        size_t ncap = need * 2;
        char *p = realloc(*out, ncap);
        if (!p) return 0;
        *out = p; *cap = ncap;
    }
    memcpy(*out + *len, s, n);
    *len += n;
    (*out)[*len] = 0;
    return 1;
}

/* append all rows of sql as csv lines (no header); returns 0 on prepare failure/OOM.
   Each row is built in a dynamically-grown buffer so that very long fields (e.g.
   a long 备注) never truncate and shift the columns. */
static int csv_append_rows(char **out, size_t *cap, size_t *len, const char *sql) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) return 0;
    size_t lcap = 256, llen = 0;
    char *line = malloc(lcap);
    if (!line) { sqlite3_finalize(stmt); return 0; }
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        llen = 0; line[0] = 0;
        int cols = sqlite3_column_count(stmt);
        for (int i = 0; i < cols; i++) {
            const unsigned char *v = sqlite3_column_text(stmt, i);
            const char *s = v ? (const char *)v : "";
            /* csv escape: wrap in quotes if contains comma/quote/newline */
            int needs = v && (strchr(s, ',') || strchr(s, '"') || strchr(s, '\n'));
            size_t sl = strlen(s);
            size_t add = sl + (needs ? 2 + sl : 1) + 1;   /* 引号/逗号/内部引号 + NUL */
            if (llen + add + 2 > lcap) {
                size_t ncap = (llen + add + 2) * 2;
                char *p = realloc(line, ncap);
                if (!p) { free(line); sqlite3_finalize(stmt); return 0; }
                line = p; lcap = ncap;
            }
            if (i) line[llen++] = ',';
            if (needs) {
                line[llen++] = '"';
                for (const char *p = s; *p; p++) { if (*p == '"') line[llen++] = '"'; line[llen++] = *p; }
                line[llen++] = '"';
            } else {
                memcpy(line + llen, s, sl); llen += sl;
            }
            line[llen] = 0;
        }
        line[llen++] = '\n'; line[llen] = 0;
        if (!csv_append(out, cap, len, line)) break;
    }
    free(line);
    sqlite3_finalize(stmt);
    return 1;
}

/* append one section: optional "\n# title\n" + header line + rows.
   title==NULL means first section (header must stay on line 1). */
static int csv_append_section(char **out, size_t *cap, size_t *len,
                              const char *title, const char *header, const char *sql) {
    if (title) {
        if (!csv_append(out, cap, len, "\n# ")) return 0;
        if (!csv_append(out, cap, len, title)) return 0;
        if (!csv_append(out, cap, len, "\n")) return 0;
    }
    if (!csv_append(out, cap, len, header)) return 0;
    return csv_append_rows(out, cap, len, sql);
}

/* CSV export. Returns malloc'd string, caller frees. */
char *assets_export_csv(void) {
    size_t cap = 8192, len = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    out[0] = 0;
    /* UTF-8 BOM：Excel/记事本按 BOM 识别中文，避免乱码（S6 修复） */
    memcpy(out, "\xEF\xBB\xBF", 3);
    len = 3;
    out[3] = 0;

    /* 导出格式与 /api/import.csv 的导入格式完全一致：
       导出的 CSV 可直接重新导入（换机迁移 / 结构重整），形成闭环。 */
    static const char *SEC_SQL =
        "SELECT COALESCE(sys.name,''),COALESCE(b.name,''),COALESCE(fl.name,''),COALESCE(l.name,''),"
        "COALESCE(dt.name,''),COALESCE(m.name,''),COALESCE(md.model_no,''),"
        "a.asset_tag,COALESCE(a.ip_address,''),COALESCE(a.status,''),COALESCE(a.notes,'')"
        " FROM assets a"
        " LEFT JOIN systems sys ON a.system_id=sys.id"
        " LEFT JOIN locations l ON a.location_id=l.id"
        " LEFT JOIN floors fl ON l.floor_id=fl.id"
        " LEFT JOIN buildings b ON fl.building_id=b.id"
        " LEFT JOIN device_types dt ON a.device_type_id=dt.id"
        " LEFT JOIN manufacturers m ON a.manufacturer_id=m.id"
        " LEFT JOIN models md ON a.model_id=md.id"
        " ORDER BY b.name,fl.name,l.name,a.asset_tag";

    if (!csv_append_section(&out, &cap, &len, NULL,
            "系统,楼栋,楼层,位置,设备分类,厂家,型号,设备名称,IP地址,状态,备注\n", SEC_SQL)) {
        free(out); return NULL;
    }
    return out;
}

