INSERT OR IGNORE INTO generation_bindings(generation_id,provider_id)
 SELECT generation_id,'sqlite_vec_l3' FROM generations WHERE published_at IS NOT NULL;
