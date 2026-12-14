"""Memory facade schemas shared by resident declarations and the public catalogue."""
from __future__ import annotations

from typing import Literal

from pydantic import Field

from pal.execution.io_tool_models import _strict_model


MemoryCapabilitiesMemoryIntrospectionProviderRecallInput = _strict_model(
    'MemoryCapabilitiesMemoryIntrospectionProviderRecallInput',
    {
        'provider_id': (str | None, Field(None, min_length=1, pattern=r'\S', description='Optional exact provider ID from a prior memory result or the official pal memory providers CLI. Omit for normal recall from the active provider. Supply the original provider when reconciling a mutation after a provider switch; this does not switch the active provider. Unknown providers fail without fallback.')),
        'mem_ref': (str | None, Field(None, pattern=r'^(fact|case):.+$', description='Exact durable reference. When supplied, reads the record directly without semantic search or index refresh; queries/topic_scope/limit are not used. kind/task_id still constrain visibility.')),
        'queries': (list[str], Field(None, description='One to three focused natural-language search strings for the remembered fact, preference, project context, prior decision, repair lesson, failure case, or candidate memory. Include concrete names, modules, error text, symptoms, failed fixes, or user terms when known. Do not paste large raw context; summarize the lookup target.')),
        'topic_scope': (list[str], Field(None, description='Optional short topic keywords that narrow retrieval, such as a project, subsystem, user preference area, or failure domain. This is semantic narrowing, not the storage scope; do not use system/task here.')),
        'task_id': (str, Field(None, description='Optional exact task, work order, run, or bunshin task identifier from current context. When provided, recall is narrowed to task-scoped memories for that task. Do not invent or guess task ids.')),
        'limit': (int, Field(5, description='Maximum memories to return. Use 3-5 by default; use a larger value only when comparing several possible matches.', ge=1, le=10)),
        'kind': (Literal['fact', 'case'], Field(None, description='Optional memory type filter. Use fact for stable facts, preferences, project context, or prior decisions. Use case for prior failures, debugging attempts, repair lessons, task experience, or when current work hits an error and prior pitfall/fix experience may exist.')),
        'view': (Literal['summary', 'origin'], Field('summary', description='Use summary by default for normal work. Use origin only when provenance, source text, or extra detail is needed to resolve a conflict, update/delete a memory safely, or audit where the memory came from.')),
    },
)

MemoryCapabilitiesMemoryIntrospectionProviderWriteInputStar = _strict_model(
    'MemoryCapabilitiesMemoryIntrospectionProviderWriteInputStar',
    {
        'situation': (str, Field(..., description='The situation or failure context that future Pal should recognize.')),
        'task': (str, Field(..., description='The task or objective Pal was trying to complete in that situation.')),
        'action': (str, Field(..., description='The action, repair, or decision that mattered.')),
        'result': (str, Field(..., description='The outcome, lesson, or observed result that makes the case reusable.')),
    },
)

MemoryCapabilitiesMemoryIntrospectionProviderWriteInput = _strict_model(
    'MemoryCapabilitiesMemoryIntrospectionProviderWriteInput',
    {
        'kind': (Literal['fact', 'case'], Field(..., description='Use fact for stable facts, preferences, project context, or decisions. Use case for reusable task/failure/repair lessons; case requires star.')),
        'source_event_id': (str, Field(None, description='Used only for case memories, ignored for facts. For a case, optional exact incident/event identifier from current context, copied from observed source evidence. Do not invent one or use a shared task, endpoint, symptom or repair name as event identity. Omit when unknown; such cases remain separate during dreaming.')),
        'summary': (str, Field(..., description='Concise prompt-ready memory text future Pal can read directly.')),
        'search_text': (str, Field(..., description='Retrieval/source text with concrete names, symptoms, decisions, or wording. This can be longer than summary but should not be raw unrelated context.')),
        'topics': (list[str], Field(None, description='Optional short semantic topic tags such as project, subsystem, preference area, or failure domain.')),
        'task_id': (str, Field(None, description='Optional exact task, work order, run, or bunshin task id from current context. Providing it binds this memory to that task scope. Do not invent task ids.')),
        'star': (MemoryCapabilitiesMemoryIntrospectionProviderWriteInputStar, Field(None, description="Required when kind='case'; omit for fact memories. Pass a JSON object with situation, task, action and result, never a JSON string. STAR case detail for reusable failures, repairs, or task lessons.")),
    },
)

MemoryCapabilitiesMemoryIntrospectionProviderUpdateInputStar = _strict_model(
    'MemoryCapabilitiesMemoryIntrospectionProviderUpdateInputStar',
    {
        'situation': (str, Field(..., description='The situation or failure context that future Pal should recognize.')),
        'task': (str, Field(..., description='The task or objective Pal was trying to complete in that situation.')),
        'action': (str, Field(..., description='The action, repair, or decision that mattered.')),
        'result': (str, Field(..., description='The outcome, lesson, or observed result that makes the case reusable.')),
    },
)

MemoryCapabilitiesMemoryIntrospectionProviderUpdateInput = _strict_model(
    'MemoryCapabilitiesMemoryIntrospectionProviderUpdateInput',
    {
        'mem_ref': (str, Field(..., description='Opaque memory ref returned by recall_memory. Copy the complete value, including prefixes such as fact: or case:.')),
        'content': (str, Field(..., min_length=1, pattern=r'\S', description='Complete replacement memory content, including still-valid details. Updates the current summary and retrieval/origin text together; prior revisions remain archived.')),
        'topics': (list[str], Field(None, description='Optional replacement topic tags for retrieval narrowing.')),
        'star': (MemoryCapabilitiesMemoryIntrospectionProviderUpdateInputStar, Field(None, description='Optional full STAR replacement for a case memory. If provided, all four fields are required. Do not use star for fact memories.')),
    },
)

MemoryCapabilitiesMemoryIntrospectionProviderDeleteInput = _strict_model(
    'MemoryCapabilitiesMemoryIntrospectionProviderDeleteInput',
    {
        'mem_ref': (str, Field(..., description='Opaque memory ref returned by recall_memory. Copy the complete value, including prefixes such as fact: or case:.')),
        'reason': (str, Field(None)),
    },
)

MemoryCapabilitiesMemoryIntrospectionProviderSetActiveProviderInput = _strict_model(
    'MemoryCapabilitiesMemoryIntrospectionProviderSetActiveProviderInput',
    {
        'name': (str, Field(..., description='Exact memory backend name from pal memory providers. Backend selection is maintained through the pal memory CLI.')),
    },
)

PluginsL3SqliteVecSQLiteVecL3PluginRefreshIndexesInput = _strict_model(
    'PluginsL3SqliteVecSQLiteVecL3PluginRefreshIndexesInput',
    {
        'limit': (int, Field(None)),
        'retry_failed': (bool, Field(None)),
    },
)

PluginsL3StubsL3ProviderCapabilityMixinRefreshIndexesInput = _strict_model(
    'PluginsL3StubsL3ProviderCapabilityMixinRefreshIndexesInput',
    {
        'limit': (int, Field(None)),
        'retry_failed': (bool, Field(None)),
    },
)
