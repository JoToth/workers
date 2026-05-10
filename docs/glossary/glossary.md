# Glossary

**Worker**  
A thread owned by `ThreadPool` that executes tasks.

**Sticky task**  
A task that is scheduled onto a specific worker to improve cache locality.

**Connector**  
A transport adapter that provides multi-process / multi-node messaging.

**Factory**  
Creates connectors. Factories return nullable pointers so features can be compiled out.

**Stop token**  
`std::stop_token` used to coordinate shutdown and unblock waits.
