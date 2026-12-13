"""Physical checks shared by both Dreaming candidate producers."""
import hashlib
import math


def queue_missing(storage, provider, clusters, replacements):
    repo = provider.repository
    expected = {doc["document_id"] for cluster in clusters for doc in cluster.members}
    for replacement in replacements:
        expected.difference_update(replacement["source_refs"])
        expected.add(replacement["new_ref"])
    actual = {row["document_id"] for row in repo.list_projection_rows()}
    if actual != expected or actual.intersection(storage.deleted_refs()):
        raise RuntimeError("candidate coverage or deletion validation failed")
    for ref in actual:
        metadata = repo.get_embedding(f"{ref}:primary")
        document = repo.get_document(ref)
        source_hash = hashlib.sha256(document["search_text"].encode("utf-8")).hexdigest() if document else None
        if metadata is None or metadata.source_text_hash != source_hash:
            provider._mark_document_pending(ref)
    return actual


def verify_candidate(storage, provider, clusters, replacements):
    actual = queue_missing(storage, provider, clusters, replacements)
    repo = provider.repository
    provider.refresh_indexes(limit=8)
    while repo.list_pending_embeddings(limit=8):
        result = provider.refresh_indexes(limit=8)
        if not result.get("refreshed"):
            raise RuntimeError("candidate embedding preparation failed")
    verify_indexes(storage, provider, actual)


def verify_indexes(storage, provider, actual):
    repo = provider.repository
    if repo.list_failed_embeddings(limit=1):
        raise RuntimeError("candidate has failed embeddings")
    for ref in actual:
        document = repo.get_document(ref)
        if not document or not document["summary"].strip() or not document["search_text"].strip():
            raise RuntimeError("candidate contains an invalid document")
        for metadata in repo.Embedding.select().where(repo.Embedding.document_id == ref):
            blob = repo.get_vector_blob(metadata.embedding_id)
            if metadata.index_status != "ready" or blob is None:
                raise RuntimeError("candidate index is incomplete")
            from pal.memory.repository import deserialize_vector
            vector = deserialize_vector(blob)
            profile = provider._embedding_profile()
            if (metadata.source_text_hash != hashlib.sha256(document["search_text"].encode("utf-8")).hexdigest()
                    or metadata.provider_id != provider._embedding_provider_id()
                    or metadata.model_name != provider._embedding_model_name()
                    or profile != {"model_revision": metadata.model_revision,
                                   "text_processing_version": metadata.text_processing_version}
                    or not vector or not all(math.isfinite(value) for value in vector)
                    or repo.Vector.get_by_id(metadata.embedding_id).dimension != len(vector)):
                raise RuntimeError("candidate vector does not match its document or embedding profile")
            repo.ensure_vec_index_synced(provider_id=metadata.provider_id, model_name=metadata.model_name,
                                         dimension=len(vector))
        from pal.shared.text_search import jieba_search_terms
        if ref not in repo.list_fts_term_candidates(jieba_search_terms(document["search_text"])[:24], limit=max(12, len(actual))):
            raise RuntimeError("candidate lexical retrieval failed")
    if repo.database.execute_sql("PRAGMA integrity_check").fetchone()[0] != "ok":
        raise RuntimeError("candidate integrity check failed")
    private = storage.open(repo.generation_id, read_only=True)
    try:
        for ref in actual:
            if private.get_document(ref) is None:
                raise RuntimeError("candidate private read failed")
    finally:
        private.close()
