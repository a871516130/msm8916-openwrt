#include "app.h"

/* Build a standard error json object: {"error": msg} */
json_object *json_reply_error(int code, const char *msg) {
    (void)code;
    json_object *o = json_object_new_object();
    json_object_object_add(o, "error", json_object_new_string(msg ? msg : "unknown error"));
    return o;
}

/* Return the string value of a json field (pointer valid while obj is alive),
 * or NULL if absent / not a string. */
const char *json_str_field(json_object *o, const char *name) {
    json_object *v = NULL;
    if (!json_object_object_get_ex(o, name, &v)) return NULL;
    if (json_object_is_type(v, json_type_string))
        return json_object_get_string(v);
    if (json_object_is_type(v, json_type_int) || json_object_is_type(v, json_type_double))
        return json_object_get_string(v);
    return NULL;
}

/* Return the integer value of a json field, or 0. */
long json_int_field(json_object *o, const char *name) {
    json_object *v = NULL;
    if (!json_object_object_get_ex(o, name, &v)) return 0;
    if (json_object_is_type(v, json_type_int))
        return (long)json_object_get_int64(v);
    if (json_object_is_type(v, json_type_double))
        return (long)json_object_get_double(v);   /* S14 修复：浮点字段取整 */
    if (json_object_is_type(v, json_type_string)) {
        const char *s = json_object_get_string(v);
        return (long)strtol(s ? s : "", NULL, 10);
    }
    return 0;
}

const char *asset_status_default(void) {
    return "在库";
}

int db_affected(sqlite3_stmt *stmt) {
    (void)stmt;
    return sqlite3_changes(g_db);
}
