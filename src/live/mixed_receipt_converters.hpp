#pragma once
// Keep the transitional mixed extension on the same receipt codecs as the
// standalone images. Only its legacy backend translates Python exceptions.
namespace portal {
template <class T> struct MixedReceipt {
    static PyObject* to(py_backend::context_t&, T value) {
        return history_py_detail::checked(image::Codec<T>::to(std::move(value)).release());
    }
};
template <>
struct py_backend::converter<image::auth::Receipt> : MixedReceipt<image::auth::Receipt> {};
template <>
struct py_backend::converter<image::auth::SealReceipt> : MixedReceipt<image::auth::SealReceipt> {};
template <>
struct py_backend::converter<image::checkpoint::Receipt>
    : MixedReceipt<image::checkpoint::Receipt> {};
template <>
struct py_backend::converter<image::checkpoint::InventoryReceipt>
    : MixedReceipt<image::checkpoint::InventoryReceipt> {};
template <>
struct py_backend::converter<image::SourceReceipt> : MixedReceipt<image::SourceReceipt> {};
template <>
struct py_backend::converter<image::artifact_read_py::Receipt>
    : MixedReceipt<image::artifact_read_py::Receipt> {};
template <>
struct py_backend::converter<image::artifact_read_py::WriteReceipt>
    : MixedReceipt<image::artifact_read_py::WriteReceipt> {};
template <> struct py_backend::converter<image::artifact_read_py::Mutation> {
    static optional<image::artifact_read_py::Mutation> from(context_t&, PyObject* raw) {
        return image::Codec<image::artifact_read_py::Mutation>::from(raw);
    }
};
}
