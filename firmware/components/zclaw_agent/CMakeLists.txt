idf_component_register(SRCS "agent.c" "registry.c" "tool_stream.c" "upstream/json_util.c" "upstream/llm_auth.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "upstream"
                       REQUIRES json)
