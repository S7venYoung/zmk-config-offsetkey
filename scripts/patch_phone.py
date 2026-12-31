"""Isolate the second LE identity (Offsetkey Link) from HID profiles and split."""
from pathlib import Path
import sys


def patch(app, zephyr):
    app = Path(app)
    host = Path(zephyr) / 'subsys/bluetooth/host'
    link_dir = Path(__file__).resolve().parents[1] / 'src/link'
    changes = {}

    def edit(path, old, new, count=1):
        text = changes.get(path) or path.read_text()
        if text.count(old) != count:
            raise RuntimeError(
                f'{path}: expected {count} instances of {old!r}, found {text.count(old)}'
            )
        changes[path] = text.replace(old, new)

    # Reserve one persistent Link bond while keeping existing HID profile indices.
    edit(app / 'include/zmk/ble.h', 'CONFIG_BT_MAX_PAIRED', '(CONFIG_BT_MAX_PAIRED - 1)', 2)
    ble = app / 'src/ble.c'
    edit(ble, 'if (info.role != BT_CONN_ROLE_PERIPHERAL) {',
         'if (info.id != BT_ID_DEFAULT || info.role != BT_CONN_ROLE_PERIPHERAL) {', 3)
    check = '    if (info.role == BT_CONN_ROLE_PERIPHERAL && !pairing_allowed_for_current_profile(conn)) {'
    edit(ble, check, '''    if (info.id != BT_ID_DEFAULT) {
        extern bool offsetkey_phone_pairing(struct bt_conn *);
        return offsetkey_phone_pairing(conn) ? BT_SECURITY_ERR_SUCCESS : BT_SECURITY_ERR_PAIR_NOT_ALLOWED;
    }
''' + check)
    split = app / 'src/split/bluetooth/central.c'
    hook = 'static void split_central_disconnected(struct bt_conn *conn, uint8_t reason) {'
    edit(split, hook, hook + '''
    struct bt_conn_info offsetkey_info;
    if (bt_conn_get_info(conn, &offsetkey_info) || offsetkey_info.id != BT_ID_DEFAULT) return;''')

    # Hide keyboard HID services from the Link identity during ATT discovery and access.
    att = host / 'att.c'
    edit(att, 'bt_gatt_foreach_attr(', 'offsetkey_foreach(chan->att->conn, ', 9)
    anchor = '/* Descriptor of application-specific authorization callbacks'
    edit(att, anchor, '#include "offsetkey_phone_filter.h"\n\n' + anchor)
    changes[host / 'offsetkey_phone_filter.h'] = (link_dir / 'phone_filter.h').read_text()
    changes[host / 'phone_uuid.h'] = (link_dir / 'phone_uuid.h').read_text()

    gap = host / 'gatt.c'
    edit(gap, 'const char *name = bt_get_name();',
         'const char *name = conn && conn->id == 1 ? "Offsetkey Link" : bt_get_name();')
    edit(gap, 'uint16_t appearance = sys_cpu_to_le16(bt_get_appearance());',
         'uint16_t appearance = sys_cpu_to_le16(conn && conn->id == 1 ? 0 : bt_get_appearance());')
    for opt, value in [('MIN_INT', 24), ('MAX_INT', 36), ('LATENCY', 0), ('TIMEOUT', 400)]:
        edit(gap, f'sys_cpu_to_le16(CONFIG_BT_PERIPHERAL_PREF_{opt});',
             f'sys_cpu_to_le16(conn && conn->id == 1 ? {value} : CONFIG_BT_PERIPHERAL_PREF_{opt});')
    edit(host / 'conn.c', '} else if (IS_ENABLED(CONFIG_BT_GAP_AUTO_UPDATE_CONN_PARAMS)) {',
         '} else if (conn->id == BT_ID_DEFAULT && IS_ENABLED(CONFIG_BT_GAP_AUTO_UPDATE_CONN_PARAMS)) {')

    for path, data in changes.items():
        path.write_text(data)
    print('Offsetkey Link: companion identity isolated from HID profiles and split')


if __name__ == '__main__':
    patch(*sys.argv[1:])
