# Glossary

**Worker**  
An execution context in the direct Workers API, or a lower-level task lane
when discussing a `ThreadPool`. Use the corresponding documented handle type.

**Sticky task**  
A task targeted to a lane for locality. Strict targeting stays on that lane;
preferred targeting can permit stealing.

**Connector**  
A transport adapter that provides multi-process / multi-node messaging.

**Factory**  
Creates connectors. Factories return nullable pointers so features can be compiled out.

**Stop token**  
`std::stop_token` used to coordinate shutdown and unblock waits.
