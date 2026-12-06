#include "trace.h"

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    trace_open(argv[1]);
    trace_event("rx", "receive");
    trace_field_str("port", "eth1");
    trace_field_int("vid", 10);
    trace_field_bool("tagged", false);
    trace_commit();
    trace_event("drop", "vlan-classify");
    trace_field_str("reason", "vlan_not_member");
    trace_commit();
    trace_close();
    return 0;
}
