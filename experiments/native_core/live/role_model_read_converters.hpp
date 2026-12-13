#pragma once
namespace portal {
template <> struct py_backend::converter<::pal::native_v1::model::role_read::Capture> {
    static PyObject* to(context_t& ctx, ::pal::native_v1::model::role_read::Capture value) {
        using namespace ::pal::native_v1::model;
        py_backend::object_ref catalogue(
            history_py_detail::checked(
                converter<endpoints::Inventory>::to(ctx, std::move(value.catalogue))),
            py_backend::ref_policy::owned);
        py_backend::object_ref settings(
            history_py_detail::checked(
                converter<::pal::native_v1::model::settings::SnapshotReceipt>::to(
                    ctx, std::move(value.settings))),
            py_backend::ref_policy::owned);
        return history_py_detail::checked(
            Py_BuildValue("(NN)", catalogue.release(), settings.release()));
    }
};
}
