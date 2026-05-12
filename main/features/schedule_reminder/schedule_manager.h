#ifndef SCHEDULE_MANAGER_H
#define SCHEDULE_MANAGER_H

#include "mcp_server.h"
#include "schedule_reminder.h"

class ScheduleManager {
public:
    static void RegisterMcpTools();

private:
    static ReturnValue AddScheduleTool(const PropertyList& properties);
    static ReturnValue ListSchedulesTool(const PropertyList& properties);
    static ReturnValue RemoveScheduleTool(const PropertyList& properties);
    static ReturnValue ClearAllSchedulesTool(const PropertyList& properties);
    static ReturnValue UpdateScheduleTool(const PropertyList& properties);
    static ReturnValue StartCountdownTool(const PropertyList& properties);

    static PropertyList GetAddScheduleProperties();
    static PropertyList GetRemoveScheduleProperties();
    static PropertyList GetUpdateScheduleProperties();
    static PropertyList GetStartCountdownProperties();
};

#endif
