using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Text.Json;
using System.Text.Json.Nodes;
using Kerberos.Core;
using Kerberos.Scene;

namespace Kerberos
{
    /// <summary>
    /// Reflection-based schema and JSON codec for serialized script fields.
    /// The native editor uses the schema to build inspectors and exchanges
    /// complex field values (arrays, dictionaries, user structs) as JSON.
    /// </summary>
    internal static class ScriptSerialization
    {
        private const int MaxDepth = 32;

        private static readonly Dictionary<string, Type> KnownTypes = new();

        public static void Reset()
        {
            KnownTypes.Clear();
        }

        public static bool TryGetKnownType(string name, out Type type)
        {
            return KnownTypes.TryGetValue(name, out type!);
        }

        public static JsonObject BuildClassSchema(Type type)
        {
            var fields = new JsonArray();
            foreach (FieldInfo field in GetSerializableFields(type))
            {
                fields.Add(new JsonObject
                {
                    ["name"] = field.Name,
                    ["type"] = BuildTypeSchemaSafe(field.FieldType, new HashSet<Type>(), 0)
                });
            }

            return new JsonObject { ["fields"] = fields };
        }

        private static JsonObject BuildTypeSchemaSafe(Type type, HashSet<Type> visiting, int depth)
        {
            try
            {
                return BuildTypeSchema(type, visiting, depth);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine(
                    $"[ScriptGlue] Unsupported script field type '{type.FullName}': {ex.Message}");
                return new JsonObject { ["kind"] = "Char", ["unsupported"] = true };
            }
        }

        public static JsonObject BuildTypeSchema(Type type, HashSet<Type> visiting, int depth)
        {
            if (depth > MaxDepth)
                throw new NotSupportedException($"Script field type '{type.FullName}' nests too deeply.");

            string? leafKind = GetLeafKind(type);
            if (leafKind != null)
            {
                if (type.IsEnum)
                    return BuildTypeSchema(Enum.GetUnderlyingType(type), visiting, depth + 1);
                return new JsonObject { ["kind"] = leafKind };
            }

            if (type.IsEnum)
                return BuildTypeSchema(Enum.GetUnderlyingType(type), visiting, depth + 1);

            if (type.IsArray && type.GetArrayRank() == 1)
            {
                RegisterType(type);
                return new JsonObject
                {
                    ["kind"] = "Array",
                    ["element"] = BuildTypeSchema(type.GetElementType()!, visiting, depth + 1)
                };
            }

            if (IsListType(type))
            {
                RegisterType(type);
                return new JsonObject
                {
                    ["kind"] = "Array",
                    ["element"] = BuildTypeSchema(type.GetGenericArguments()[0], visiting, depth + 1)
                };
            }

            if (IsDictionaryType(type))
            {
                RegisterType(type);
                Type[] arguments = type.GetGenericArguments();
                return new JsonObject
                {
                    ["kind"] = "Dictionary",
                    ["key"] = BuildTypeSchema(arguments[0], visiting, depth + 1),
                    ["value"] = BuildTypeSchema(arguments[1], visiting, depth + 1)
                };
            }

            if (!type.IsValueType && !type.IsClass)
                throw new NotSupportedException($"Script field type '{type.FullName}' is not supported.");

            if (type == typeof(object) || type.IsAbstract || type.IsInterface)
                throw new NotSupportedException($"Script field type '{type.FullName}' is not serializable.");

            if (Nullable.GetUnderlyingType(type) != null)
                throw new NotSupportedException($"Nullable script field type '{type.FullName}' is not supported.");

            if (!type.IsValueType && type.GetConstructor(Type.EmptyTypes) == null)
                throw new NotSupportedException(
                    $"Reference script field type '{type.FullName}' needs a parameterless constructor.");

            if (!visiting.Add(type))
                throw new NotSupportedException($"Script field type '{type.FullName}' contains a reference cycle.");

            try
            {
                RegisterType(type);
                var members = new JsonArray();
                foreach (FieldInfo field in GetSerializableFields(type))
                {
                    members.Add(new JsonObject
                    {
                        ["name"] = field.Name,
                        ["type"] = BuildTypeSchemaSafe(field.FieldType, visiting, depth + 1)
                    });
                }

                return new JsonObject
                {
                    ["kind"] = "Struct",
                    ["typeName"] = type.FullName ?? type.Name,
                    ["members"] = members
                };
            }
            finally
            {
                visiting.Remove(type);
            }
        }

        public static object? CreateDefaultValue(Type type)
        {
            if (type == typeof(string))
                return string.Empty;

            if (type.IsArray && type.GetArrayRank() == 1)
                return Array.CreateInstance(type.GetElementType()!, 0);

            if (IsListType(type) || IsDictionaryType(type))
                return Activator.CreateInstance(type);

            if (type.IsValueType)
                return Activator.CreateInstance(type);

            return null;
        }

        public static void WriteValue(Utf8JsonWriter writer, object? value, Type type, int depth = 0)
        {
            if (depth > MaxDepth)
            {
                writer.WriteNullValue();
                return;
            }

            if (type.IsEnum)
            {
                Type underlying = Enum.GetUnderlyingType(type);
                if (value == null)
                    writer.WriteNullValue();
                else
                    WritePrimitive(writer, Convert.ChangeType(value, underlying), underlying);
                return;
            }

            string? leafKind = GetLeafKind(type);
            if (leafKind != null)
            {
                WriteLeaf(writer, value, type);
                return;
            }

            if (type.IsArray && type.GetArrayRank() == 1)
            {
                Type elementType = type.GetElementType()!;
                writer.WriteStartArray();
                if (value is Array array)
                {
                    foreach (object? element in array)
                        WriteValue(writer, element, elementType, depth + 1);
                }
                writer.WriteEndArray();
                return;
            }

            if (IsListType(type))
            {
                Type elementType = type.GetGenericArguments()[0];
                writer.WriteStartArray();
                if (value is IEnumerable list)
                {
                    foreach (object? element in list)
                        WriteValue(writer, element, elementType, depth + 1);
                }
                writer.WriteEndArray();
                return;
            }

            if (IsDictionaryType(type))
            {
                Type[] arguments = type.GetGenericArguments();
                Type keyType = arguments[0];
                Type valueType = arguments[1];

                writer.WriteStartArray();
                if (value is IDictionary dictionary)
                {
                    foreach (DictionaryEntry entry in dictionary)
                    {
                        writer.WriteStartObject();
                        writer.WritePropertyName("Key");
                        WriteValue(writer, entry.Key, keyType, depth + 1);
                        writer.WritePropertyName("Value");
                        WriteValue(writer, entry.Value, valueType, depth + 1);
                        writer.WriteEndObject();
                    }
                }
                writer.WriteEndArray();
                return;
            }

            if (value == null)
            {
                writer.WriteNullValue();
                return;
            }

            writer.WriteStartObject();
            foreach (FieldInfo field in GetSerializableFields(type))
            {
                writer.WritePropertyName(field.Name);
                WriteValue(writer, field.GetValue(value), field.FieldType, depth + 1);
            }
            writer.WriteEndObject();
        }

        public static object? ReadValue(JsonElement element, Type type, int depth = 0)
        {
            if (depth > MaxDepth)
                throw new JsonException($"Script field value for '{type.FullName}' nests too deeply.");

            if (type.IsEnum)
            {
                Type underlying = Enum.GetUnderlyingType(type);
                object? numeric = ReadValue(element, underlying, depth + 1);
                if (numeric == null)
                    return Activator.CreateInstance(type);
                return Enum.ToObject(type, numeric);
            }

            string? leafKind = GetLeafKind(type);
            if (leafKind != null)
                return ReadLeaf(element, type);

            if (type.IsArray && type.GetArrayRank() == 1)
            {
                if (element.ValueKind == JsonValueKind.Null)
                    return CreateDefaultValue(type);

                if (element.ValueKind != JsonValueKind.Array)
                    throw new JsonException($"Expected an array for '{type.FullName}'.");

                Type elementType = type.GetElementType()!;
                int count = element.GetArrayLength();
                Array array = Array.CreateInstance(elementType, count);
                int index = 0;
                foreach (JsonElement elementJson in element.EnumerateArray())
                    array.SetValue(ReadValue(elementJson, elementType, depth + 1), index++);
                return array;
            }

            if (IsListType(type))
            {
                if (element.ValueKind == JsonValueKind.Null)
                    return CreateDefaultValue(type);

                if (element.ValueKind != JsonValueKind.Array)
                    throw new JsonException($"Expected an array for '{type.FullName}'.");

                Type elementType = type.GetGenericArguments()[0];
                if (Activator.CreateInstance(type) is not IList list)
                    throw new JsonException($"Cannot construct list type '{type.FullName}'.");

                foreach (JsonElement elementJson in element.EnumerateArray())
                    list.Add(ReadValue(elementJson, elementType, depth + 1));
                return list;
            }

            if (IsDictionaryType(type))
            {
                if (element.ValueKind == JsonValueKind.Null)
                    return CreateDefaultValue(type);

                if (element.ValueKind != JsonValueKind.Array)
                    throw new JsonException($"Expected a dictionary entry array for '{type.FullName}'.");

                Type[] arguments = type.GetGenericArguments();
                Type keyType = arguments[0];
                Type valueType = arguments[1];
                if (Activator.CreateInstance(type) is not IDictionary dictionary)
                    throw new JsonException($"Cannot construct dictionary type '{type.FullName}'.");

                foreach (JsonElement entryJson in element.EnumerateArray())
                {
                    if (entryJson.ValueKind != JsonValueKind.Object)
                        throw new JsonException($"Dictionary entry for '{type.FullName}' is not an object.");

                    object? key = entryJson.TryGetProperty("Key", out JsonElement keyJson)
                        ? ReadValue(keyJson, keyType, depth + 1)
                        : CreateDefaultValue(keyType);
                    object? value = entryJson.TryGetProperty("Value", out JsonElement valueJson)
                        ? ReadValue(valueJson, valueType, depth + 1)
                        : CreateDefaultValue(valueType);

                    dictionary.Add(key!, value);
                }
                return dictionary;
            }

            if (element.ValueKind == JsonValueKind.Null)
                return CreateDefaultValue(type);

            if (element.ValueKind != JsonValueKind.Object)
                throw new JsonException($"Expected an object for '{type.FullName}'.");

            object instance = Activator.CreateInstance(type)
                ?? throw new JsonException($"Cannot construct '{type.FullName}'.");

            foreach (FieldInfo field in GetSerializableFields(type))
            {
                if (element.TryGetProperty(field.Name, out JsonElement memberJson))
                    field.SetValue(instance, ReadValue(memberJson, field.FieldType, depth + 1));
            }

            return instance;
        }

        private static IEnumerable<FieldInfo> GetSerializableFields(Type type)
        {
            return type
                .GetFields(BindingFlags.Instance | BindingFlags.Public)
                .Where(field => !field.IsStatic && !field.IsLiteral && !field.IsInitOnly)
                .OrderBy(field => field.MetadataToken);
        }

        private static void RegisterType(Type type)
        {
            string name = type.FullName ?? type.Name;
            KnownTypes[name] = type;
        }

        private static bool IsListType(Type type)
        {
            return type.IsGenericType && type.GetGenericTypeDefinition() == typeof(List<>);
        }

        private static bool IsDictionaryType(Type type)
        {
            return type.IsGenericType && type.GetGenericTypeDefinition() == typeof(Dictionary<,>);
        }

        private static string? GetLeafKind(Type type)
        {
            if (type == typeof(string)) return "String";
            if (type == typeof(bool)) return "Bool";
            if (type == typeof(byte)) return "Byte";
            if (type == typeof(char)) return "Char";
            if (type == typeof(short)) return "Short";
            if (type == typeof(int)) return "Int";
            if (type == typeof(long)) return "Long";
            if (type == typeof(ushort)) return "UShort";
            if (type == typeof(uint)) return "UInt";
            if (type == typeof(ulong)) return "ULong";
            if (type == typeof(float)) return "Float";
            if (type == typeof(double)) return "Double";

            if (type == typeof(Vector2)) return "Vector2";
            if (type == typeof(Vector3)) return "Vector3";
            if (type == typeof(Vector4)) return "Vector4";

            if (type == typeof(MaterialRef)) return "MaterialRef";
            if (type == typeof(MeshRef)) return "MeshRef";
            if (type == typeof(TextureRef)) return "TextureRef";
            if (type == typeof(AssetHandle)) return "AssetHandle";
            if (type == typeof(PrefabRef)) return "PrefabRef";
            if (type == typeof(SoundRef)) return "SoundRef";

            if (typeof(Entity).IsAssignableFrom(type)) return "EntityRef";

            return null;
        }

        private static void WriteLeaf(Utf8JsonWriter writer, object? value, Type type)
        {
            if (type == typeof(string))
            {
                writer.WriteStringValue(value as string ?? string.Empty);
                return;
            }

            if (typeof(Entity).IsAssignableFrom(type))
            {
                writer.WriteNumberValue(value is Entity entity ? entity.GetID() : 0UL);
                return;
            }

            if (type == typeof(Vector2))
            {
                Vector2 vector = value is Vector2 typed ? typed : default;
                writer.WriteStartArray();
                writer.WriteNumberValue(vector.X);
                writer.WriteNumberValue(vector.Y);
                writer.WriteEndArray();
                return;
            }

            if (type == typeof(Vector3))
            {
                Vector3 vector = value is Vector3 typed ? typed : default;
                writer.WriteStartArray();
                writer.WriteNumberValue(vector.X);
                writer.WriteNumberValue(vector.Y);
                writer.WriteNumberValue(vector.Z);
                writer.WriteEndArray();
                return;
            }

            if (type == typeof(Vector4))
            {
                Vector4 vector = value is Vector4 typed ? typed : default;
                writer.WriteStartArray();
                writer.WriteNumberValue(vector.X);
                writer.WriteNumberValue(vector.Y);
                writer.WriteNumberValue(vector.Z);
                writer.WriteNumberValue(vector.W);
                writer.WriteEndArray();
                return;
            }

            if (value == null)
            {
                writer.WriteNumberValue(0);
                return;
            }

            if (type == typeof(MaterialRef)) { writer.WriteNumberValue(((MaterialRef)value).Handle); return; }
            if (type == typeof(MeshRef)) { writer.WriteNumberValue(((MeshRef)value).Handle); return; }
            if (type == typeof(TextureRef)) { writer.WriteNumberValue(((TextureRef)value).Handle); return; }
            if (type == typeof(AssetHandle)) { writer.WriteNumberValue(((AssetHandle)value).Handle); return; }
            if (type == typeof(PrefabRef)) { writer.WriteNumberValue(((PrefabRef)value).Handle); return; }
            if (type == typeof(SoundRef)) { writer.WriteNumberValue(((SoundRef)value).Handle); return; }

            WritePrimitive(writer, value, type);
        }

        private static object? ReadLeaf(JsonElement element, Type type)
        {
            if (type == typeof(string))
            {
                if (element.ValueKind == JsonValueKind.Null)
                    return string.Empty;
                return element.ValueKind == JsonValueKind.String
                    ? element.GetString() ?? string.Empty
                    : element.GetRawText();
            }

            if (typeof(Entity).IsAssignableFrom(type))
            {
                ulong entityID = element.ValueKind == JsonValueKind.Number
                    ? element.GetUInt64()
                    : 0UL;
                return CreateEntityReference(type, entityID);
            }

            if (type == typeof(Vector2))
            {
                float[] values = ReadFloatArray(element, 2);
                return new Vector2(values[0], values[1]);
            }

            if (type == typeof(Vector3))
            {
                float[] values = ReadFloatArray(element, 3);
                return new Vector3(values[0], values[1], values[2]);
            }

            if (type == typeof(Vector4))
            {
                float[] values = ReadFloatArray(element, 4);
                return new Vector4(values[0], values[1], values[2], values[3]);
            }

            if (type == typeof(MaterialRef)) return CreateHandleStruct(type, ReadUInt64(element));
            if (type == typeof(MeshRef)) return CreateHandleStruct(type, ReadUInt64(element));
            if (type == typeof(TextureRef)) return CreateHandleStruct(type, ReadUInt64(element));
            if (type == typeof(AssetHandle)) return CreateHandleStruct(type, ReadUInt64(element));
            if (type == typeof(PrefabRef)) return CreateHandleStruct(type, ReadUInt64(element));
            if (type == typeof(SoundRef)) return CreateHandleStruct(type, ReadUInt64(element));

            if (type == typeof(bool))
                return element.ValueKind == JsonValueKind.True ||
                    (element.ValueKind == JsonValueKind.Number && element.GetInt64() != 0);

            if (type == typeof(char))
            {
                if (element.ValueKind == JsonValueKind.String)
                {
                    string text = element.GetString() ?? string.Empty;
                    return text.Length > 0 ? text[0] : '\0';
                }
                return (char)element.GetInt32();
            }

            if (type == typeof(byte)) return element.GetByte();
            if (type == typeof(short)) return element.GetInt16();
            if (type == typeof(int)) return element.GetInt32();
            if (type == typeof(long)) return element.GetInt64();
            if (type == typeof(ushort)) return element.GetUInt16();
            if (type == typeof(uint)) return element.GetUInt32();
            if (type == typeof(ulong)) return element.GetUInt64();
            if (type == typeof(float)) return element.GetSingle();
            if (type == typeof(double)) return element.GetDouble();

            throw new JsonException($"Unsupported script field leaf type '{type.FullName}'.");
        }

        private static void WritePrimitive(Utf8JsonWriter writer, object value, Type type)
        {
            if (type == typeof(bool)) { writer.WriteBooleanValue((bool)value); return; }
            if (type == typeof(byte)) { writer.WriteNumberValue((byte)value); return; }
            if (type == typeof(char)) { writer.WriteNumberValue((char)value); return; }
            if (type == typeof(short)) { writer.WriteNumberValue((short)value); return; }
            if (type == typeof(int)) { writer.WriteNumberValue((int)value); return; }
            if (type == typeof(long)) { writer.WriteNumberValue((long)value); return; }
            if (type == typeof(ushort)) { writer.WriteNumberValue((ushort)value); return; }
            if (type == typeof(uint)) { writer.WriteNumberValue((uint)value); return; }
            if (type == typeof(ulong)) { writer.WriteNumberValue((ulong)value); return; }
            if (type == typeof(float)) { writer.WriteNumberValue((float)value); return; }
            if (type == typeof(double)) { writer.WriteNumberValue((double)value); return; }
            throw new NotSupportedException($"Unsupported script field primitive '{type.FullName}'.");
        }

        private static ulong ReadUInt64(JsonElement element)
        {
            return element.ValueKind switch
            {
                JsonValueKind.Number => element.GetUInt64(),
                JsonValueKind.Null => 0,
                _ => ulong.Parse(element.GetRawText())
            };
        }

        private static float[] ReadFloatArray(JsonElement element, int count)
        {
            float[] values = new float[count];
            if (element.ValueKind == JsonValueKind.Array)
            {
                int index = 0;
                foreach (JsonElement component in element.EnumerateArray())
                {
                    if (index >= count) break;
                    values[index++] = component.GetSingle();
                }
            }
            return values;
        }

        private static object CreateEntityReference(Type type, ulong entityID)
        {
            if (entityID != 0)
            {
                Entity? existing = ScriptGlue.GetInstance(entityID, type);
                if (existing != null)
                    return existing;
            }

            if (type == typeof(Entity))
                return new Entity(entityID);

            ConstructorInfo? constructor = type.GetConstructor(
                BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic,
                null, new[] { typeof(ulong) }, null);
            if (constructor != null)
                return constructor.Invoke(new object[] { entityID });

            object? instance = Activator.CreateInstance(type, true);
            if (instance == null)
                throw new JsonException($"Cannot construct entity reference '{type.FullName}'.");

            FieldInfo? idField = typeof(Entity).GetField(
                "ID", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            idField?.SetValue(instance, entityID);
            return instance;
        }

        private static object CreateHandleStruct(Type type, ulong handle)
        {
            ConstructorInfo? constructor = type.GetConstructor(new[] { typeof(ulong) });
            if (constructor != null)
                return constructor.Invoke(new object[] { handle });

            object boxed = Activator.CreateInstance(type)!;
            FieldInfo? handleField = type.GetField(
                "Handle", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
            handleField?.SetValue(boxed, handle);
            return boxed;
        }
    }
}
