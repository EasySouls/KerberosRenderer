using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Text;
using System.Text.Json;
using Kerberos;
using Kerberos.Core;
using Kerberos.Scene;

namespace Kerberos
{
    /// <summary>
    /// Bridge between the C++ engine and the C# scripting system.
    /// Provides [UnmanagedCallersOnly] entry points for the .NET hosting API.
    /// </summary>
    public static class ScriptGlue
    {
        [StructLayout(LayoutKind.Sequential)]
        private struct ScriptCollisionPayload
        {
            public ulong OtherEntityID;
            public float ContactPointX;
            public float ContactPointY;
            public float ContactPointZ;
            public float ContactNormalX;
            public float ContactNormalY;
            public float ContactNormalZ;
            public float PenetrationDepth;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct ScriptAnimationEventParameterPayload
        {
            public IntPtr Name;
            public IntPtr StringValue;
            public ulong AssetValue;
            public float VectorX;
            public float VectorY;
            public float VectorZ;
            public float FloatValue;
            public int IntValue;
            public byte Type;
            public byte BoolValue;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct ScriptAnimationEventPayload
        {
            public IntPtr Name;
            public IntPtr Payload;
            public IntPtr ClipName;
            public float Time;
            public float Duration;
            public float Weight;
            public byte Phase;
            public uint Flags;
            public IntPtr Parameters;
            public uint ParameterCount;
        }

        private static Assembly? s_CoreAssembly;
        private static Assembly? s_UserAssembly;
        private static AssemblyLoadContext? s_UserContext;
        private static Type? s_EntityBaseClass;
        private static readonly Dictionary<string, Type> EntityClasses = new();
        private static readonly Dictionary<ulong, Dictionary<string, Entity>> EntityInstances = new();

        // Cached MethodInfo for OnCreate and OnUpdate
        private static readonly Dictionary<Type, MethodInfo?> OnCreateMethods = new();
        private static readonly Dictionary<Type, MethodInfo?> OnUpdateMethods = new();
        private static readonly Dictionary<Type, MethodInfo?> OnPauseUpdateMethods = new();
        private static readonly Dictionary<Type, MethodInfo?> OnCollisionEnterMethods = new();
        private static readonly Dictionary<Type, MethodInfo?> OnCollisionPersistMethods = new();
        private static readonly Dictionary<Type, MethodInfo?> OnCollisionExitMethods = new();
        private static readonly Dictionary<Type, MethodInfo?> OnAnimationEventMethods = new();
        private static readonly Dictionary<Type, ConstructorInfo?> UlongConstructors = new();

        // ====================================================================
        // Assembly Loading
        // ====================================================================

        /// <summary>
        /// Collectible load context for the user's project assembly. The core
        /// KerberosScriptCoreLib assembly is shared from the default context so
        /// user script types derive from the exact same Entity base type.
        /// </summary>
        private sealed class UserScriptLoadContext : AssemblyLoadContext
        {
            public UserScriptLoadContext() : base(isCollectible: true) { }

            protected override Assembly? Load(AssemblyName assemblyName)
            {
                // Share the already-loaded core library so user script types
                // derive from the exact same Entity base type. Do not probe the
                // output directory: the user assembly is built against this
                // assembly instance.
                if (s_CoreAssembly != null && assemblyName.Name == s_CoreAssembly.GetName().Name)
                    return s_CoreAssembly;

                return null;
            }
        }

        [UnmanagedCallersOnly]
        public static int LoadAssemblyClasses(IntPtr coreAssemblyPathPtr, IntPtr userAssemblyPathPtr)
        {
            try
            {
                // This bridge executes from KerberosScriptCoreLib itself.
                // Loading the same DLL again via Assembly.LoadFrom can create a second
                // assembly identity, which breaks `constructed as Entity` casts.
                s_CoreAssembly = typeof(ScriptGlue).Assembly;

                EntityClasses.Clear();
                OnCreateMethods.Clear();
                OnUpdateMethods.Clear();
                OnPauseUpdateMethods.Clear();
                OnCollisionEnterMethods.Clear();
                OnCollisionPersistMethods.Clear();
                OnCollisionExitMethods.Clear();
                OnAnimationEventMethods.Clear();
                UlongConstructors.Clear();
                EntityInstances.Clear();
                ScriptSerialization.Reset();

                // Unload any previously loaded user assembly.
                if (s_UserContext != null)
                {
                    s_UserAssembly = null;
                    s_UserContext.Unload();
                    s_UserContext = null;
                }

                s_EntityBaseClass = s_CoreAssembly.GetType("Kerberos.Scene.Entity");
                if (s_EntityBaseClass == null)
                    return 0;

                // Load the user project assembly into a collectible context.
                string? userAssemblyPath = userAssemblyPathPtr == IntPtr.Zero
                    ? null
                    : Marshal.PtrToStringAnsi(userAssemblyPathPtr);
                if (!string.IsNullOrEmpty(userAssemblyPath) && File.Exists(userAssemblyPath))
                {
                    s_UserContext = new UserScriptLoadContext();
                    s_UserAssembly = s_UserContext.LoadFromAssemblyPath(userAssemblyPath);
                }

                RegisterEntityTypes(s_CoreAssembly);
                if (s_UserAssembly != null)
                    RegisterEntityTypes(s_UserAssembly);

                Console.Error.WriteLine($"[ScriptGlue] Loaded core assembly: {s_CoreAssembly.FullName}");
                Console.Error.WriteLine($"[ScriptGlue] Loaded user assembly: {s_UserAssembly?.FullName ?? "<none>"}");
                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] LoadAssemblyClasses failed: {ex}");
                return 0;
            }
        }

        private static void RegisterEntityTypes(Assembly assembly)
        {
            foreach (var type in assembly.GetTypes())
            {
                if (!type.IsSubclassOf(s_EntityBaseClass!) || type.IsAbstract)
                    continue;

                string fullName = type.FullName ?? type.Name;
                EntityClasses[fullName] = type;

                // Cache method lookups
                OnCreateMethods[type] = type.GetMethod("OnCreate",
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public);
                OnUpdateMethods[type] = type.GetMethod("OnUpdate",
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public,
                    null, new[] { typeof(float) }, null);
                OnPauseUpdateMethods[type] = type.GetMethod("OnPauseUpdate",
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public,
                    null, new[] { typeof(float) }, null);
                OnCollisionEnterMethods[type] = type.GetMethod("OnCollisionEnter",
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public,
                    null, new[] { typeof(Collision) }, null);
                OnCollisionPersistMethods[type] = type.GetMethod("OnCollisionPersist",
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public,
                    null, new[] { typeof(Collision) }, null);
                OnCollisionExitMethods[type] = type.GetMethod("OnCollisionExit",
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public,
                    null, new[] { typeof(Collision) }, null);
                OnAnimationEventMethods[type] = type.GetMethod("OnAnimationEvent",
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public,
                    null, new[] { typeof(AnimationEvent) }, null);
                UlongConstructors[type] = type.GetConstructor(
                    BindingFlags.Instance | BindingFlags.NonPublic | BindingFlags.Public,
                    null, new[] { typeof(ulong) }, null);
            }
        }

        // ====================================================================
        // Class Queries
        // ====================================================================

        [UnmanagedCallersOnly]
        public static int ClassExists(IntPtr classNamePtr)
        {
            string className = Marshal.PtrToStringAnsi(classNamePtr)!;
            return EntityClasses.ContainsKey(className) ? 1 : 0;
        }

        /// <summary>
        /// Gets the number of serializable (public) fields for a given class.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetClassFieldCount(IntPtr classNamePtr)
        {
            string className = Marshal.PtrToStringAnsi(classNamePtr)!;
            if (!EntityClasses.TryGetValue(className, out var type))
                return 0;

            var fields = type.GetFields(BindingFlags.Instance | BindingFlags.Public);
            return fields.Length;
        }

        /// <summary>
        /// Gets field info for a class. Writes field names and type names into the provided buffers.
        /// fieldNamesBuffer: pointer to array of IntPtr (each pointing to a char buffer)
        /// fieldTypeNamesBuffer: pointer to array of IntPtr (each pointing to a char buffer)
        /// bufferSize: size of each individual char buffer
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetClassFields(IntPtr classNamePtr, IntPtr fieldNamesBuffer, IntPtr fieldTypeNamesBuffer, int maxFields, int bufferSize)
        {
            try
            {
                string className = Marshal.PtrToStringAnsi(classNamePtr)!;
                if (!EntityClasses.TryGetValue(className, out var type))
                    return 0;

                var fields = type.GetFields(BindingFlags.Instance | BindingFlags.Public);
                int count = Math.Min(fields.Length, maxFields);

                for (int i = 0; i < count; i++)
                {
                    IntPtr namePtr = Marshal.ReadIntPtr(fieldNamesBuffer, i * IntPtr.Size);
                    IntPtr typePtr = Marshal.ReadIntPtr(fieldTypeNamesBuffer, i * IntPtr.Size);

                    string typeName = typeof(Entity).IsAssignableFrom(fields[i].FieldType)
                        ? "Kerberos.Scene.Entity"
                        : fields[i].FieldType.FullName ?? fields[i].FieldType.Name;

                    WriteStringToBuffer(fields[i].Name, namePtr, bufferSize);
                    WriteStringToBuffer(typeName, typePtr, bufferSize);
                }

                return count;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] GetClassFields failed: {ex}");
                return 0;
            }
        }

        /// <summary>
        /// Reads the declared default value of a script field by constructing a
        /// throwaway instance. The editor uses this when a script gains a new
        /// field so the serialized field initializer starts from the C# default
        /// instead of a zeroed buffer.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetDefaultFieldValue(IntPtr classNamePtr, IntPtr fieldNamePtr, IntPtr outValue, int bufferSize)
        {
            try
            {
                string className = Marshal.PtrToStringAnsi(classNamePtr)!;
                if (!EntityClasses.TryGetValue(className, out var type))
                    return 0;

                var field = type.GetField(Marshal.PtrToStringAnsi(fieldNamePtr)!,
                    BindingFlags.Instance | BindingFlags.Public);
                if (field == null || type.GetConstructor(Type.EmptyTypes) == null)
                    return 0;

                object? instance = Activator.CreateInstance(type);
                if (instance == null)
                    return 0;

                object? value = field.GetValue(instance);

                if (field.FieldType == typeof(string))
                {
                    WriteStringToBuffer((value as string) ?? string.Empty, outValue, bufferSize);
                    return 1;
                }

                if (value == null)
                    return 0;

                return MarshalValueToBuffer(value, outValue, bufferSize);
            }
            catch
            {
                return 0;
            }
        }

        /// <summary>
        /// Builds the recursive field schema for a script class as JSON. The
        /// native side uses this to render arrays, dictionaries, and user
        /// structs in the inspector.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetClassSchema(IntPtr classNamePtr, IntPtr outBuffer, int bufferSize)
        {
            try
            {
                string className = Marshal.PtrToStringAnsi(classNamePtr)!;
                if (!EntityClasses.TryGetValue(className, out var type))
                    return 0;

                return WriteJsonToBuffer(ScriptSerialization.BuildClassSchema(type).ToJsonString(),
                    outBuffer, bufferSize);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] GetClassSchema failed: {ex}");
                return 0;
            }
        }

        /// <summary>
        /// Serializes a complex field value as JSON.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetFieldValueJson(ulong entityID, IntPtr classNamePtr, IntPtr fieldNamePtr,
            IntPtr outValue, int bufferSize)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;

                string fieldName = Marshal.PtrToStringAnsi(fieldNamePtr)!;
                var field = instance.GetType().GetField(fieldName, BindingFlags.Instance | BindingFlags.Public);
                if (field == null)
                    return 0;

                string json = SerializeValueToJson(field.GetValue(instance), field.FieldType);
                return WriteJsonToBuffer(json, outValue, bufferSize);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] GetFieldValueJson failed: {ex}");
                return 0;
            }
        }

        /// <summary>
        /// Assigns a complex field value from JSON.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int SetFieldValueJson(ulong entityID, IntPtr classNamePtr, IntPtr fieldNamePtr,
            IntPtr valuePtr, int valueSize)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;

                string fieldName = Marshal.PtrToStringAnsi(fieldNamePtr)!;
                var field = instance.GetType().GetField(fieldName, BindingFlags.Instance | BindingFlags.Public);
                if (field == null)
                    return 0;

                string json = valuePtr == IntPtr.Zero
                    ? "null"
                    : Marshal.PtrToStringUTF8(valuePtr, valueSize) ?? "null";

                using JsonDocument document = JsonDocument.Parse(json);
                object? value = ScriptSerialization.ReadValue(document.RootElement, field.FieldType);
                field.SetValue(instance, value);
                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] SetFieldValueJson failed: {ex}");
                return 0;
            }
        }

        /// <summary>
        /// Reads a complex field's declared default value as JSON.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetDefaultFieldValueJson(IntPtr classNamePtr, IntPtr fieldNamePtr,
            IntPtr outValue, int bufferSize)
        {
            try
            {
                string className = Marshal.PtrToStringAnsi(classNamePtr)!;
                if (!EntityClasses.TryGetValue(className, out var type))
                    return 0;

                var field = type.GetField(Marshal.PtrToStringAnsi(fieldNamePtr)!,
                    BindingFlags.Instance | BindingFlags.Public);
                if (field == null || type.GetConstructor(Type.EmptyTypes) == null)
                    return 0;

                object? instance = Activator.CreateInstance(type);
                if (instance == null)
                    return 0;

                string json = SerializeValueToJson(field.GetValue(instance), field.FieldType);
                return WriteJsonToBuffer(json, outValue, bufferSize);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] GetDefaultFieldValueJson failed: {ex}");
                return 0;
            }
        }

        /// <summary>
        /// Creates a default value for a registered field type and serializes it
        /// as JSON. Used when the inspector adds a new array/dictionary element.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetDefaultValueJson(IntPtr typeNamePtr, IntPtr outValue, int bufferSize)
        {
            try
            {
                string typeName = Marshal.PtrToStringAnsi(typeNamePtr)!;
                Type? type = null;
                if (!ScriptSerialization.TryGetKnownType(typeName, out type))
                    type = s_CoreAssembly?.GetType(typeName);

                if (type == null && s_UserAssembly != null)
                    type = s_UserAssembly.GetType(typeName);

                if (type == null)
                    return 0;

                string json = SerializeValueToJson(
                    ScriptSerialization.CreateDefaultValue(type), type);
                return WriteJsonToBuffer(json, outValue, bufferSize);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] GetDefaultValueJson failed: {ex}");
                return 0;
            }
        }

        // ====================================================================
        // Instance Management
        // ====================================================================

        [UnmanagedCallersOnly]
        public static int CreateInstance(ulong entityID, IntPtr classNamePtr)
        {
            try
            {
                string className = Marshal.PtrToStringAnsi(classNamePtr)!;
                if (!EntityClasses.TryGetValue(className, out var type))
                    return 0;

                Entity? instance;

                // Try constructor with ulong parameter first
                if (UlongConstructors.TryGetValue(type, out var ctor) && ctor != null)
                {
                    Console.WriteLine($"[ScriptGlue] Creating instance of {className} with ulong constructor");
                    object constructed = ctor.Invoke([entityID]);
                    instance = constructed as Entity;
                }
                else
                {
                    // Fall back to default constructor + set ID via reflection
                    Console.WriteLine($"[ScriptGlue] Creating instance of {className} with default constructor");
                    instance = (Entity?)Activator.CreateInstance(type, true);
                    if (instance != null)
                    {
                        var idField = typeof(Entity).GetField("ID", BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic);
                        idField?.SetValue(instance, entityID);
                    }
                }

                if (instance == null)
                {
                    Console.Error.WriteLine($"[ScriptGlue] Failed to create instance of {className}");
                    return 0;
                }

                if (!EntityInstances.TryGetValue(entityID, out var instances))
                {
                    instances = new Dictionary<string, Entity>();
                    EntityInstances[entityID] = instances;
                }

                instances[className] = instance;
                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] CreateInstance failed: {ex}");
                Console.Error.WriteLine(ex.StackTrace);
                return 0;
            }
        }

        [UnmanagedCallersOnly]
        public static void DestroyInstance(ulong entityID, IntPtr classNamePtr)
        {
            if (classNamePtr == IntPtr.Zero)
                return;

            string className = Marshal.PtrToStringAnsi(classNamePtr)!;
            if (!EntityInstances.TryGetValue(entityID, out var instances))
                return;

            instances.Remove(className);
            if (instances.Count == 0)
                EntityInstances.Remove(entityID);
        }

        [UnmanagedCallersOnly]
        public static void ClearInstances()
        {
            EntityInstances.Clear();
        }

        /// <summary>
        /// Gets the managed script instance of the requested type for an entity.
        /// Used by InternalCalls.Entity_GetScriptInstance and Entity.As&lt;T&gt;().
        /// </summary>
        public static Entity? GetInstance(ulong entityID, Type type)
        {
            if (!EntityInstances.TryGetValue(entityID, out var instances))
                return null;

            foreach (var instance in instances.Values)
            {
                if (type.IsInstanceOfType(instance))
                    return instance;
            }

            return null;
        }

        /// <summary>
        /// Resolves the managed script instance for an entity and class name.
        /// </summary>
        private static bool TryGetInstance(ulong entityID, IntPtr classNamePtr, out Entity? instance)
        {
            instance = null;

            if (classNamePtr == IntPtr.Zero || !EntityInstances.TryGetValue(entityID, out var instances))
                return false;

            string className = Marshal.PtrToStringAnsi(classNamePtr)!;
            if (!instances.TryGetValue(className, out var found))
                return false;

            instance = found;
            return true;
        }

        // ====================================================================
        // Method Invocation
        // ====================================================================

        [UnmanagedCallersOnly]
        public static int InvokeOnCreate(ulong entityID, IntPtr classNamePtr)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;

                var type = instance.GetType();
                if (OnCreateMethods.TryGetValue(type, out var method) && method != null)
                {
                    method.Invoke(instance, null);
                }

                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] InvokeOnCreate failed for entity {entityID}: {ex}");
                return 0;
            }
        }

        [UnmanagedCallersOnly]
        public static int InvokeOnUpdate(ulong entityID, IntPtr classNamePtr, float deltaTime)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;

                var type = instance.GetType();
                if (OnUpdateMethods.TryGetValue(type, out var method) && method != null)
                {
                    method.Invoke(instance, new object[] { deltaTime });
                }

                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] InvokeOnUpdate failed for entity {entityID}: {ex}");
                return 0;
            }
        }

        [UnmanagedCallersOnly]
        public static int InvokeOnPauseUpdate(ulong entityID, IntPtr classNamePtr, float deltaTime)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;

                var type = instance.GetType();
                if (OnPauseUpdateMethods.TryGetValue(type, out var method) && method != null)
                {
                    method.Invoke(instance, new object[] { deltaTime });
                }

                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] InvokeOnPauseUpdate failed for entity {entityID}: {ex}");
                return 0;
            }
        }

        [UnmanagedCallersOnly]
        public static int InvokeOnCollisionEnter(ulong entityID, IntPtr classNamePtr, IntPtr eventPtr)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;
                if (eventPtr == IntPtr.Zero)
                    return 0;

                var type = instance.GetType();
                if (OnCollisionEnterMethods.TryGetValue(type, out var method) && method != null)
                {
                    Collision collision = ToManagedCollision(eventPtr);
                    method.Invoke(instance, new object[] { collision });
                }

                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] InvokeOnCollisionEnter failed for entity {entityID}: {ex}");
                return 0;
            }
        }

        [UnmanagedCallersOnly]
        public static int InvokeOnCollisionPersist(ulong entityID, IntPtr classNamePtr, IntPtr eventPtr)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;
                if (eventPtr == IntPtr.Zero)
                    return 0;
                var type = instance.GetType();
                if (OnCollisionPersistMethods.TryGetValue(type, out var method) && method != null)
                {
                    Collision collision = ToManagedCollision(eventPtr);
                    method.Invoke(instance, new object[] { collision });
                }
                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] InvokeOnCollisionPersist failed for entity {entityID}: {ex}");
                return 0;
            }
        }

        [UnmanagedCallersOnly]
        public static int InvokeOnCollisionExit(ulong entityID, IntPtr classNamePtr, IntPtr eventPtr)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;
                if (eventPtr == IntPtr.Zero)
                    return 0;
                var type = instance.GetType();
                if (OnCollisionExitMethods.TryGetValue(type, out var method) && method != null)
                {
                    Collision collision = ToManagedCollision(eventPtr);
                    method.Invoke(instance, new object[] { collision });
                }
                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] InvokeOnCollisionExit failed for entity {entityID}: {ex}");
                return 0;
            }
        }

        [UnmanagedCallersOnly]
        public static int InvokeOnAnimationEvent(ulong entityID, IntPtr classNamePtr, IntPtr payloadPtr)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;
                if (payloadPtr == IntPtr.Zero)
                    return 0;

                ScriptAnimationEventPayload payload =
                    Marshal.PtrToStructure<ScriptAnimationEventPayload>(payloadPtr);

                AnimationEventParameter[] parameters =
                    new AnimationEventParameter[payload.ParameterCount];
                if (payload.ParameterCount > 0 && payload.Parameters != IntPtr.Zero)
                {
                    int parameterSize = Marshal.SizeOf<ScriptAnimationEventParameterPayload>();
                    for (int i = 0; i < payload.ParameterCount; i++)
                    {
                        ScriptAnimationEventParameterPayload parameter =
                            Marshal.PtrToStructure<ScriptAnimationEventParameterPayload>(
                                IntPtr.Add(payload.Parameters, i * parameterSize));

                        parameters[i] = new AnimationEventParameter(
                            Marshal.PtrToStringAnsi(parameter.Name) ?? string.Empty,
                            (AnimationEventParameterType)parameter.Type,
                            parameter.BoolValue != 0,
                            parameter.IntValue,
                            parameter.FloatValue,
                            new Vector3(parameter.VectorX, parameter.VectorY, parameter.VectorZ),
                            Marshal.PtrToStringAnsi(parameter.StringValue) ?? string.Empty,
                            parameter.AssetValue);
                    }
                }

                var animationEvent = new AnimationEvent(
                    Marshal.PtrToStringAnsi(payload.Name) ?? string.Empty,
                    Marshal.PtrToStringAnsi(payload.Payload) ?? string.Empty,
                    Marshal.PtrToStringAnsi(payload.ClipName) ?? string.Empty,
                    payload.Time,
                    payload.Duration,
                    payload.Weight,
                    (AnimationEventPhase)payload.Phase,
                    payload.Flags,
                    parameters);

                var type = instance.GetType();
                if (OnAnimationEventMethods.TryGetValue(type, out var method) && method != null)
                    method.Invoke(instance, new object[] { animationEvent });

                return 1;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine($"[ScriptGlue] InvokeOnAnimationEvent failed for entity {entityID}: {ex}");
                return 0;
            }
        }

        private static Collision ToManagedCollision(IntPtr payloadPtr)
        {
            ScriptCollisionPayload payload = Marshal.PtrToStructure<ScriptCollisionPayload>(payloadPtr);
            return new Collision
            {
                Entity = new Entity(payload.OtherEntityID),
                ContactPoint = new Vector3(payload.ContactPointX, payload.ContactPointY, payload.ContactPointZ),
                WorldNormal = new Vector3(payload.ContactNormalX, payload.ContactNormalY, payload.ContactNormalZ),
                PenetrationDepth = payload.PenetrationDepth
            };
        }

        // ====================================================================
        // Field Access
        // ====================================================================

        /// <summary>
        /// Generic field getter that copies field value bytes to a buffer.
        /// Supports: int, float, double, long, bool, byte, short, string, and blittable structs (Vector2/3/4).
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetFieldValue(ulong entityID, IntPtr classNamePtr, IntPtr fieldNamePtr, IntPtr outValue, int bufferSize)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;

                string fieldName = Marshal.PtrToStringAnsi(fieldNamePtr)!;
                var field = instance.GetType().GetField(fieldName, BindingFlags.Instance | BindingFlags.Public);
                if (field == null)
                    return 0;

                object? value = field.GetValue(instance);

                if (field.FieldType == typeof(string))
                {
                    WriteStringToBuffer((value as string) ?? string.Empty, outValue, bufferSize);
                    return 1;
                }

                if (value == null)
                    return 0;

                return MarshalValueToBuffer(value, outValue, bufferSize);
            }
            catch
            {
                return 0;
            }
        }

        /// <summary>
        /// Generic field setter that reads field value bytes from a buffer.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int SetFieldValue(ulong entityID, IntPtr classNamePtr, IntPtr fieldNamePtr, IntPtr valuePtr, int valueSize)
        {
            try
            {
                if (!TryGetInstance(entityID, classNamePtr, out var instance) || instance == null)
                    return 0;

                string fieldName = Marshal.PtrToStringAnsi(fieldNamePtr)!;
                var field = instance.GetType().GetField(fieldName, BindingFlags.Instance | BindingFlags.Public);
                if (field == null)
                    return 0;

                object? value = UnmarshalValueFromBuffer(field.FieldType, valuePtr, valueSize);

                // Entity references may legitimately be null (no entity assigned).
                if (value == null && !typeof(Entity).IsAssignableFrom(field.FieldType))
                    return 0;
                
                if (field.FieldType == typeof(string))
                {
                    field.SetValue(instance, Marshal.PtrToStringUTF8(valuePtr) ?? string.Empty);
                    return 1;
                }

                field.SetValue(instance, value);
                return 1;
            }
            catch
            {
                return 0;
            }
        }

        // ====================================================================
        // Entity Class Enumeration (for editor)
        // ====================================================================

        [UnmanagedCallersOnly]
        public static int GetEntityClassCount()
        {
            return EntityClasses.Count;
        }

        /// <summary>
        /// Gets entity class names. Writes names into the provided buffer.
        /// </summary>
        [UnmanagedCallersOnly]
        public static int GetEntityClassNames(IntPtr namesBuffer, int maxNames, int bufferSize)
        {
            try
            {
                int count = 0;
                foreach (var name in EntityClasses.Keys)
                {
                    if (count >= maxNames)
                        break;

                    IntPtr namePtr = Marshal.ReadIntPtr(namesBuffer, count * IntPtr.Size);
                    WriteStringToBuffer(name, namePtr, bufferSize);
                    count++;
                }
                return count;
            }
            catch
            {
                return 0;
            }
        }

        // ====================================================================
        // Helpers
        // ====================================================================

        private static void WriteStringToBuffer(string str, IntPtr buffer, int bufferSize)
        {
            byte[] bytes = System.Text.Encoding.UTF8.GetBytes(str);
            int len = Math.Min(bytes.Length, bufferSize - 1);
            Marshal.Copy(bytes, 0, buffer, len);
            Marshal.WriteByte(buffer, len, 0); // Null terminate
        }

        private static string SerializeValueToJson(object? value, Type type)
        {
            using var stream = new MemoryStream();
            using (var writer = new Utf8JsonWriter(stream))
            {
                ScriptSerialization.WriteValue(writer, value, type);
            }
            return Encoding.UTF8.GetString(stream.ToArray());
        }

        /// <summary>
        /// Copies UTF-8 JSON into a native buffer. Returns the required byte
        /// count excluding the null terminator; the payload is only written
        /// when the buffer can hold it plus the terminator.
        /// </summary>
        private static int WriteJsonToBuffer(string json, IntPtr buffer, int bufferSize)
        {
            byte[] bytes = Encoding.UTF8.GetBytes(json);
            if (buffer == IntPtr.Zero || bufferSize < bytes.Length + 1)
                return bytes.Length;

            Marshal.Copy(bytes, 0, buffer, bytes.Length);
            Marshal.WriteByte(buffer, bytes.Length, 0);
            return bytes.Length;
        }

        private static int MarshalValueToBuffer(object value, IntPtr buffer, int bufferSize)
        {
            if (value is Entity entity)
            {
                if (bufferSize < sizeof(ulong)) return 0;
                Marshal.WriteInt64(buffer, (long)entity.GetID());
                return 1;
            }

            switch (value)
            {
                case bool b:
                    if (bufferSize < 1) return 0;
                    Marshal.WriteByte(buffer, b ? (byte)1 : (byte)0);
                    return 1;
                case byte by:
                    if (bufferSize < 1) return 0;
                    Marshal.WriteByte(buffer, by);
                    return 1;
                case char c:
                    if (bufferSize < 1) return 0;
                    Marshal.WriteByte(buffer, (byte)c);
                    return 1;
                case short s:
                    if (bufferSize < 2) return 0;
                    Marshal.WriteInt16(buffer, s);
                    return 1;
                case ushort us:
                    if (bufferSize < 2) return 0;
                    Marshal.WriteInt16(buffer, (short)us);
                    return 1;
                case int i:
                    if (bufferSize < 4) return 0;
                    Marshal.WriteInt32(buffer, i);
                    return 1;
                case uint ui:
                    if (bufferSize < 4) return 0;
                    Marshal.WriteInt32(buffer, (int)ui);
                    return 1;
                case long l:
                    if (bufferSize < 8) return 0;
                    Marshal.WriteInt64(buffer, l);
                    return 1;
                case ulong ul:
                    if (bufferSize < 8) return 0;
                    Marshal.WriteInt64(buffer, (long)ul);
                    return 1;
                case float f:
                    if (bufferSize < 4) return 0;
                    Marshal.Copy(BitConverter.GetBytes(f), 0, buffer, 4);
                    return 1;
                case double d:
                    if (bufferSize < 8) return 0;
                    Marshal.Copy(BitConverter.GetBytes(d), 0, buffer, 8);
                    return 1;
                case string s:
                    WriteStringToBuffer(s, buffer, bufferSize);
                    return 1;
                default:
                    // Try to marshal as a blittable struct (Vector2, Vector3, Vector4)
                    try
                    {
                        int size = Marshal.SizeOf(value.GetType());
                        if (size > bufferSize) return 0;
                        Marshal.StructureToPtr(value, buffer, false);
                        return 1;
                    }
                    catch
                    {
                        return 0;
                    }
            }
        }

        private static Entity? UnmarshalEntityReference(Type fieldType, IntPtr buffer, int bufferSize)
        {
            if (bufferSize < sizeof(ulong))
                return null;

            ulong entityID = (ulong)Marshal.ReadInt64(buffer);
            if (entityID == 0)
                return null;

            // Prefer an existing managed script instance when the field is
            // declared as a concrete script type, so identity is preserved.
            if (EntityInstances.TryGetValue(entityID, out var instances))
            {
                foreach (var instance in instances.Values)
                {
                    if (fieldType.IsInstanceOfType(instance))
                        return instance;
                }
            }

            if (fieldType == typeof(Entity))
                return new Entity(entityID);

            if (UlongConstructors.TryGetValue(fieldType, out var ctor) && ctor != null)
                return ctor.Invoke([entityID]) as Entity;

            return null;
        }

        private static object? UnmarshalValueFromBuffer(Type fieldType, IntPtr buffer, int bufferSize)
        {
            if (typeof(Entity).IsAssignableFrom(fieldType))
                return UnmarshalEntityReference(fieldType, buffer, bufferSize);

            if (fieldType == typeof(bool))
                return Marshal.ReadByte(buffer) != 0;
            if (fieldType == typeof(byte))
                return Marshal.ReadByte(buffer);
            if (fieldType == typeof(char))
                return (char)Marshal.ReadByte(buffer);
            if (fieldType == typeof(short))
                return Marshal.ReadInt16(buffer);
            if (fieldType == typeof(ushort))
                return (ushort)Marshal.ReadInt16(buffer);
            if (fieldType == typeof(int))
                return Marshal.ReadInt32(buffer);
            if (fieldType == typeof(uint))
                return (uint)Marshal.ReadInt32(buffer);
            if (fieldType == typeof(long))
                return Marshal.ReadInt64(buffer);
            if (fieldType == typeof(ulong))
                return (ulong)Marshal.ReadInt64(buffer);
            if (fieldType == typeof(float))
            {
                byte[] bytes = new byte[4];
                Marshal.Copy(buffer, bytes, 0, 4);
                return BitConverter.ToSingle(bytes, 0);
            }
            if (fieldType == typeof(double))
            {
                byte[] bytes = new byte[8];
                Marshal.Copy(buffer, bytes, 0, 8);
                return BitConverter.ToDouble(bytes, 0);
            }
            if (fieldType == typeof(string))
                return Marshal.PtrToStringUTF8(buffer) ?? string.Empty;

            // Try blittable struct
            try
            {
                return Marshal.PtrToStructure(buffer, fieldType);
            }
            catch
            {
                return null;
            }
        }
    }
}
