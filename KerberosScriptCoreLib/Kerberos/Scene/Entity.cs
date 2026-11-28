using System;
using Kerberos.Core;

namespace Kerberos.Scene
{
    public class Entity
    {
        protected Entity()
        {
            ID = 0;
        }

        internal Entity(ulong id)
        {
            ID = id;
        }

        protected readonly ulong ID;

        protected virtual void OnCreate() { }

        protected virtual void OnUpdate(float deltaTime) { }

        /// <summary>
        /// Called each frame while the scene is paused. Use this for pause-menu
        /// input and UI that must stay responsive while gameplay is frozen.
        /// </summary>
        protected virtual void OnPauseUpdate(float deltaTime) { }

        protected virtual void OnCollisionEnter(Collision collision) { }
        protected virtual void OnCollisionPersist(Collision collision) { }
        protected virtual void OnCollisionExit(Collision collision) { }
        protected virtual void OnAnimationEvent(AnimationEvent animationEvent) { }

        public Vector3 Translation
        {
            get
            {
                InternalCalls.TransformComponent_GetTranslation(ID, out Vector3 translation);
                return translation;
            }
            set => InternalCalls.TransformComponent_SetTranslation(ID, ref value);
        }

        public ulong GetID() => ID;

        /// <summary>
        /// Whether the underlying native entity still exists in the active scene.
        /// </summary>
        public bool IsValid => InternalCalls.Entity_IsValid(ID);

        /// <summary>
        /// The entity's display name (the native tag component).
        /// </summary>
        public string Name
        {
            get => InternalCalls.Entity_GetName(ID);
            set => InternalCalls.Entity_SetName(ID, value);
        }

        /// <summary>
        /// Attaches this entity to a named joint of the skeleton entity. The skeleton pose drives
        /// the entity's world transform; the authored local transform is not modified.
        /// </summary>
        public void AttachToSocket(Entity skeletonEntity, string jointName)
            => AttachToSocket(skeletonEntity, jointName, new Vector3(0.0f), new Vector3(0.0f), new Vector3(1.0f));

        public void AttachToSocket(Entity skeletonEntity, string jointName,
                                   Vector3 localTranslation, Vector3 localRotation, Vector3 localScale)
        {
            if (skeletonEntity == null)
                throw new ArgumentNullException(nameof(skeletonEntity));
            if (string.IsNullOrWhiteSpace(jointName))
                throw new ArgumentException("Joint name must not be empty.", nameof(jointName));

            InternalCalls.Socket_Attach(ID, skeletonEntity.GetID(), jointName,
                                        ref localTranslation, ref localRotation, ref localScale);
        }

        public void DetachFromSocket()
        {
            InternalCalls.Socket_Detach(ID);
        }

        /// <summary>
        /// Returns whether this entity has a component of type <typeparamref name="T"/>.
        /// </summary>
        public bool HasComponent<T>() where T : Component, new()
        {
            return InternalCalls.Entity_HasComponent(ID, typeof(T));
        }

        /// <summary>
        /// Returns a handle to the entity's component of type <typeparamref name="T"/>.
        /// Throws when the component is not present; use <see cref="TryGetComponent{T}(out T)"/>
        /// or <see cref="GetComponentOrNull{T}"/> for a non-throwing lookup.
        /// </summary>
        public T GetComponent<T>() where T : Component, new()
        {
            if (!HasComponent<T>())
                throw new ArgumentNullException(nameof(T));

            T component = new T() { Entity = this };
            return component;
        }

        /// <summary>
        /// Tries to get a handle to the component of type <typeparamref name="T"/>.
        /// </summary>
        public bool TryGetComponent<T>(out T component) where T : Component, new()
        {
            if (!HasComponent<T>())
            {
                component = null!;
                return false;
            }

            component = GetComponent<T>();
            return true;
        }

        /// <summary>
        /// Returns a handle to the component of type <typeparamref name="T"/>,
        /// or <c>null</c> when the entity does not have it.
        /// </summary>
        public T? GetComponentOrNull<T>() where T : Component, new()
        {
            return HasComponent<T>() ? GetComponent<T>() : null;
        }

        public void AddComponent<T>() where T : Component, new()
        {
            if (HasComponent<T>())
                throw new InvalidOperationException($"Entity already has a component of type {typeof(T).Name}");

            InternalCalls.Entity_AddComponent(ID, typeof(T));
        }
        
        /// <summary>
        /// The parent entity, or <c>null</c> when this entity is a root.
        /// </summary>
        public Entity? Parent
        {
            get
            {
                ulong parentID = InternalCalls.Entity_GetParent(ID);
                return parentID == 0 ? null : new Entity(parentID);
            }
        }

        /// <summary>
        /// Returns this entity's immediate children.
        /// </summary>
        public Entity[] GetChildren()
        {
            ulong[] childIDs = InternalCalls.Entity_GetChildren(ID);
            Entity[] children = new Entity[childIDs.Length];
            for (int i = 0; i < childIDs.Length; ++i)
                children[i] = new Entity(childIDs[i]);
            return children;
        }

        /// <summary>
        /// Finds a descendant by name. When <paramref name="recursive"/> is <c>true</c>
        /// the whole subtree is searched, otherwise only immediate children are checked.
        /// </summary>
        public Entity? FindChild(string name, bool recursive = true)
        {
            ulong childID = InternalCalls.Entity_FindChildByName(ID, name, recursive);
            return childID == 0 ? null : new Entity(childID);
        }

        /// <summary>
        /// Finds an entity in the active scene by name.
        /// </summary>
        public static Entity? FindEntityByName(string name)
        {
            ulong entityID = InternalCalls.Entity_FindEntityByName(name);
            return entityID == 0 ? null : new Entity(entityID);
        }

        /// <summary>
        /// Returns the script instance of type <typeparamref name="T"/> attached to
        /// this entity. Throws when the script is not attached; prefer
        /// <see cref="GetScript{T}"/> or <see cref="TryGetScript{T}"/>.
        /// </summary>
        public T As<T>() where T : Entity, new()
        {
            object instance = InternalCalls.Entity_GetScriptInstance(ID, typeof(T))
                              ?? throw new ArgumentNullException(nameof(ID));

            return (instance as T)!;
        }

        /// <summary>
        /// Returns the script instance of the requested type attached to this entity,
        /// or null when the entity does not have that script.
        /// </summary>
        public T? GetScript<T>() where T : Entity, new()
        {
            return InternalCalls.Entity_GetScriptInstance(ID, typeof(T)) as T;
        }
        
        /// <summary>
        /// Attempts to get the script instance of the requested type attached to this entity.
        /// </summary>
        public bool TryGetScript<T>(out T script) where T : Entity, new()
        {
            T? instance = GetScript<T>();
            if (instance == null)
            {
                script = null!;
                return false;
            }

            script = instance;
            return true;
        }

        protected static Entity Instantiate(string name)
        {
            ulong entityID = InternalCalls.Entity_Instantiate(name);
            return new Entity(entityID);
        }

        /// <summary>
        /// Spawns a prefab into the active scene and returns its instance root.
        /// When the prefab requires an instance root, the returned entity is the
        /// synthetic root and the prefab's top-level nodes are its children;
        /// otherwise the returned entity is the prefab's root node. The returned
        /// entity is invalid when the prefab cannot be loaded.
        /// </summary>
        public static Entity Instantiate(PrefabRef prefab)
        {
            ulong entityID = InternalCalls.Entity_InstantiatePrefab(prefab.Handle);
            return new Entity(entityID);
        }

        /// <summary>
        /// Spawns a prefab with an explicit instance-root name. An empty name
        /// keeps the prefab's asset name. See <see cref="Instantiate(PrefabRef)"/>
        /// for the returned-root behavior.
        /// </summary>
        public static Entity Instantiate(PrefabRef prefab, string name)
        {
            ulong entityID = InternalCalls.Entity_InstantiatePrefabNamed(prefab.Handle, name);
            return new Entity(entityID);
        }

        /// <summary>
        /// Spawns a prefab and applies a world-space translation and Euler rotation
        /// to its instance root.
        /// </summary>
        public static Entity Instantiate(PrefabRef prefab, Vector3 position, Vector3 rotation)
        {
            Entity entity = Instantiate(prefab);
            if (!entity.IsValid)
                return entity;

            entity.Translation = position;
            entity.GetComponent<TransformComponent>().Rotation = rotation;
            return entity;
        }
    }
}