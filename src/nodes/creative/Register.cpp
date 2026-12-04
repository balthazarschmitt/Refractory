// The creative nodes' families (Distort and Stylize menus).
#include "graph/NodeRegistry.h"
#include "nodes/creative/Liquify.h"

void registerRepeatNodes(NodeRegistry& r);  // RepeatNodes.cpp
void registerWarpNodes(NodeRegistry& r);    // WarpNodes.cpp
void registerSmearNodes(NodeRegistry& r);   // SmearNodes.cpp
void registerGlitchNodes(NodeRegistry& r);  // GlitchNodes.cpp
void registerPrintNodes(NodeRegistry& r);   // PrintNodes.cpp

void registerCreativeNodes(NodeRegistry& r) {
    registerRepeatNodes(r);
    registerWarpNodes(r);
    r.add<LiquifyNode>();
    registerSmearNodes(r);
    registerGlitchNodes(r);
    registerPrintNodes(r);
}
